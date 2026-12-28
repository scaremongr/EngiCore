# Windows PowerShell 5.1+ / VS 2022 x64. Packages an isolated prebuilt AiCore SDK
# matching docs/specs/PREBUILT_SDK_VPROJECT_SPEC.md.
[CmdletBinding()]
param(
    [string]$Version = '1.0.0',
    [string[]]$Configs = @('Release', 'Debug'),
    [string]$QtRoot = 'C:\Qt\6.12.1\msvc2022_64',
    [string]$DwgFramework = 'net48',
    [string]$OutDir = '',
    [string]$ZipPath = '',
    [switch]$SplitArchives,
    [switch]$SkipBuild,
    [switch]$SkipTests,
    [int]$Parallel = 0,
    [string]$BuildDir = 'build_sdk',
    [string]$CMakeGenerator = '',
    [string]$PackageSource = ''
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

# Normalize comma-separated string passed via CLI (e.g. -Configs Release,Debug)
$normConfigs = New-Object 'System.Collections.Generic.List[string]'
foreach ($c in $Configs) {
    foreach ($part in ($c -split ',')) {
        $p = $part.Trim()
        if (-not $p) { continue }
        if ($p -ieq 'Release') { $normConfigs.Add('Release') | Out-Null }
        elseif ($p -ieq 'Debug') { $normConfigs.Add('Debug') | Out-Null }
        else { throw "Unsupported config '$p'. Expected Release or Debug." }
    }
}
$Configs = @($normConfigs | Select-Object -Unique)
if ($Configs.Count -eq 0) {
    throw 'At least one configuration (Release or Debug) must be specified.'
}

if (-not $OutDir) {
    $OutDir = Join-Path $root ("artifacts\sdk\AiCoreSDK-$Version")
} elseif (-not [System.IO.Path]::IsPathRooted($OutDir)) {
    $OutDir = Join-Path $root $OutDir
}
if ($ZipPath -and (-not [System.IO.Path]::IsPathRooted($ZipPath))) {
    $ZipPath = Join-Path $root $ZipPath
}

function Write-RunnerToolchainDiagnostics {
    Write-Host "=== Runner Toolchain Diagnostics ($env:COMPUTERNAME) ===" -ForegroundColor Yellow
    foreach ($qtBase in @('C:\Qt', 'D:\Qt')) {
        if (Test-Path -LiteralPath $qtBase) {
            $dirs = @(Get-ChildItem -LiteralPath $qtBase -Directory -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Name)
            Write-Host "  $qtBase : $($dirs -join ', ')"
        } else {
            Write-Host "  $qtBase : (not found)"
        }
    }
    $vswhereCandidates = @(
        (Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'),
        'C:\ProgramData\Chocolatey\bin\vswhere.exe'
    )
    $vsCmd = Get-Command 'vswhere.exe' -ErrorAction SilentlyContinue
    if ($vsCmd -and $vsCmd.Source) { $vswhereCandidates += $vsCmd.Source }
    $foundVswhere = $vswhereCandidates | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    if ($foundVswhere) {
        $vsList = (& $foundVswhere -all -products '*' -format value -property installationPath 2>$null | Out-String).Trim()
        Write-Host "  vswhere instances:`n$vsList"
    } else {
        Write-Host "  vswhere.exe : (not found)"
    }
    Write-Host "Hint: Assign the shchekanov/vproject Specific Windows build runner (autobuild.dmt.msk) in GitLab -> a.petrov/engicore -> Settings -> CI/CD -> Runners, and disable Shared Runners (DMT-PC-100)." -ForegroundColor Yellow
}

function Resolve-QtRootForSdk {
    param([string]$Preferred)
    $candidates = New-Object 'System.Collections.Generic.List[string]'
    if ($Preferred) { $candidates.Add($Preferred) | Out-Null }
    if ($env:QT_ROOT) { $candidates.Add($env:QT_ROOT) | Out-Null }
    if ($env:qmake_x64_dir) {
        try { $candidates.Add((Split-Path -Parent $env:qmake_x64_dir.TrimEnd('\', '/'))) | Out-Null } catch {}
    }
    if ($env:QTDIR) { $candidates.Add($env:QTDIR) | Out-Null }
    $qCmd = Get-Command 'qmake.exe' -ErrorAction SilentlyContinue
    if ($qCmd -and $qCmd.Source) {
        try { $candidates.Add((Split-Path -Parent (Split-Path -Parent $qCmd.Source))) | Out-Null } catch {}
    }
    foreach ($c in $candidates) {
        if ($c -and (Test-Path -LiteralPath (Join-Path $c 'bin\qmake.exe'))) {
            return (Resolve-Path -LiteralPath $c).Path
        }
    }
    # Scan standard Qt roots across C:\ and D:\ preferring 6.12.1, then 6.12.*, then 6.10.1, then other 6.*
    $found = New-Object 'System.Collections.Generic.List[object]'
    foreach ($qtBase in @('C:\Qt', 'D:\Qt')) {
        if (!(Test-Path -LiteralPath $qtBase)) { continue }
        Get-ChildItem -LiteralPath $qtBase -Directory -Filter '6.*' -ErrorAction SilentlyContinue | ForEach-Object {
            $verDir = $_
            Get-ChildItem -LiteralPath $verDir.FullName -Directory -Filter 'msvc*_64' -ErrorAction SilentlyContinue | ForEach-Object {
                if (Test-Path -LiteralPath (Join-Path $_.FullName 'bin\qmake.exe')) {
                    $rank = 1
                    if ($verDir.Name -eq '6.12.1') { $rank = 4 }
                    elseif ($verDir.Name -like '6.12.*') { $rank = 3 }
                    elseif ($verDir.Name -eq '6.10.1') { $rank = 2 }
                    $found.Add([PSCustomObject]@{ Path = $_.FullName; Ver = $verDir.Name; Rank = $rank }) | Out-Null
                }
            }
        }
    }
    $best = $found | Sort-Object -Property Rank, Ver -Descending | Select-Object -First 1
    if ($best) {
        Write-Host "Auto-discovered Qt root: $($best.Path)"
        return (Resolve-Path -LiteralPath $best.Path).Path
    }
    Write-RunnerToolchainDiagnostics
    throw "Qt 6 (msvc*_64) not found on '$env:COMPUTERNAME'. Checked '$Preferred', QT_ROOT, qmake_x64_dir, PATH, C:\Qt, D:\Qt."
}

function Resolve-VcVarsForSdk {
    $vswhereCandidates = @(
        (Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'),
        'C:\ProgramData\Chocolatey\bin\vswhere.exe'
    )
    $vsCmd = Get-Command 'vswhere.exe' -ErrorAction SilentlyContinue
    if ($vsCmd -and $vsCmd.Source) { $vswhereCandidates += $vsCmd.Source }
    foreach ($vs in $vswhereCandidates) {
        if ($vs -and (Test-Path -LiteralPath $vs)) {
            $found = & $vs -latest -version '[17.0,)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'VC\Auxiliary\Build\vcvars64.bat' | Select-Object -First 1
            if ($found -and (Test-Path -LiteralPath $found)) { return $found }
            $foundAny = & $vs -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'VC\Auxiliary\Build\vcvars64.bat' | Select-Object -First 1
            if ($foundAny -and (Test-Path -LiteralPath $foundAny)) { return $foundAny }
        }
    }
    foreach ($rootDir in @('C:\Program Files\Microsoft Visual Studio', 'C:\Program Files (x86)\Microsoft Visual Studio', 'D:\Program Files\Microsoft Visual Studio', 'D:\Program Files (x86)\Microsoft Visual Studio')) {
        if (!(Test-Path -LiteralPath $rootDir)) { continue }
        $hit = Get-ChildItem -LiteralPath $rootDir -Recurse -Depth 5 -Filter 'vcvars64.bat' -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    return ''
}

$QtRoot = Resolve-QtRootForSdk -Preferred $QtRoot
$qmakeExe = Join-Path $QtRoot 'bin\qmake.exe'
$qtVersion = '6.12.1'
if (Test-Path -LiteralPath $qmakeExe) {
    $qvRaw = (& $qmakeExe -query QT_VERSION 2>$null | Out-String).Trim()
    if ($qvRaw) { $qtVersion = $qvRaw }
}

$globalHeader = Get-Content -LiteralPath (Join-Path $root 'src\core\AiCore_global.h') -Raw -Encoding UTF8
$abiMatch = [regex]::Match($globalHeader, '(?m)^\s*#define\s+AICORE_ABI_VERSION\s+(\d+)\b')
if (-not $abiMatch.Success) {
    throw 'Could not parse AICORE_ABI_VERSION from src\core\AiCore_global.h'
}
$abiVersion = [int]$abiMatch.Groups[1].Value

$gitCommit = ''
try { $gitCommit = (& git -C $root rev-parse --short HEAD 2>$null | Out-String).Trim() } catch {}

function Resolve-MSBuildForSdk {
    $vswhereCandidates = @(
        (Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'),
        'C:\ProgramData\Chocolatey\bin\vswhere.exe'
    )
    $cmd = Get-Command 'vswhere.exe' -ErrorAction SilentlyContinue
    if ($cmd -and $cmd.Source) { $vswhereCandidates += $cmd.Source }
    foreach ($vs in $vswhereCandidates) {
        if ($vs -and (Test-Path -LiteralPath $vs)) {
            $found = & $vs -latest -version '[17.0,)' -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\Current\Bin\MSBuild.exe' | Select-Object -First 1
            if ($found -and (Test-Path -LiteralPath $found)) { return $found }
        }
    }
    $mcmd = Get-Command 'MSBuild.exe' -ErrorAction SilentlyContinue
    if ($mcmd -and $mcmd.Source) { return $mcmd.Source }
    return ''
}

function Resolve-CMakeGeneratorForSdk {
    param([string]$Explicit)
    if ($Explicit -and $Explicit.Trim()) { return $Explicit.Trim() }
    $vswhereCandidates = @(
        (Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'),
        'C:\ProgramData\Chocolatey\bin\vswhere.exe'
    )
    $cmd = Get-Command 'vswhere.exe' -ErrorAction SilentlyContinue
    if ($cmd -and $cmd.Source) { $vswhereCandidates += $cmd.Source }
    $major = 0
    foreach ($vs in $vswhereCandidates) {
        if ($vs -and (Test-Path -LiteralPath $vs)) {
            $instVer = & $vs -latest -version '[17.0,)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion | Select-Object -First 1
            if ($instVer -and ($instVer.Trim() -match '^(\d+)')) {
                $major = [int]$Matches[1]
                break
            }
        }
    }
    if ($major -gt 0) {
        $helpText = (& cmake --help 2>$null | Out-String)
        if ($helpText) {
            foreach ($line in ($helpText -split "`r?`n")) {
                if ($line -match "^\s*\*?\s*(Visual Studio $major\s+\d{4})\b") {
                    return $Matches[1].Trim()
                }
            }
        }
        if ($major -eq 17) { return 'Visual Studio 17 2022' }
        if ($major -eq 18) { return 'Visual Studio 18 2026' }
    }
    return 'Visual Studio 17 2022'
}

function Parse-CmakeListPaths {
    param([string]$CmakeText, [string]$VarName)
    $m = [regex]::Match($CmakeText, "(?s)set\s*\(\s*$([regex]::Escape($VarName))\b([^)]*)\)")
    if (-not $m.Success) {
        throw "Could not find CMake variable '$VarName' in CMakeLists.txt"
    }
    $items = New-Object 'System.Collections.Generic.List[string]'
    foreach ($im in [regex]::Matches($m.Groups[1].Value, '\bsrc/[^\s#)]+')) {
        $items.Add($im.Value.Trim()) | Out-Null
    }
    return @($items | Select-Object -Unique)
}

function Write-Utf8NoBom {
    param([string]$Path, [string]$Content)
    $parent = Split-Path -Parent $Path
    if ($parent -and !(Test-Path -LiteralPath $parent)) {
        New-Item -Path $parent -ItemType Directory -Force | Out-Null
    }
    $enc = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($Path, $Content, $enc)
}

function New-SdkPriContent {
    return @'
# =============================================================================
# AiCore Prebuilt SDK drop-in qmake include
# Usage in consumer .pro:
#   include(path/to/AiCoreSDK/aicore_sdk.pri)
# Optional before include():
#   AICORE_NO_UI = 1    # Link only headless AiCore (zero QtWidgets)
# =============================================================================

AICORE_SDK_ROOT = $$PWD
!isEmpty(AICORE_SDK_DIR): AICORE_SDK_ROOT = $$AICORE_SDK_DIR

CONFIG += c++20
msvc {
    isEmpty(QMAKE_CXXFLAGS_CXX2A): QMAKE_CXXFLAGS += /std:c++20
    QMAKE_CXXFLAGS += /Zc:__cplusplus
}

QT += core gui network sql xml pdf
isEmpty(AICORE_NO_UI): QT += widgets

INCLUDEPATH += $$AICORE_SDK_ROOT/include/AiCore
isEmpty(AICORE_NO_UI): INCLUDEPATH += $$AICORE_SDK_ROOT/include/AiCoreUi

CONFIG(debug, debug|release) {
    AICORE_SDK_CFG = debug
} else {
    AICORE_SDK_CFG = release
}

AICORE_SDK_LIB_DIR = $$AICORE_SDK_ROOT/lib/$$AICORE_SDK_CFG
AICORE_SDK_BIN_DIR = $$AICORE_SDK_ROOT/bin/$$AICORE_SDK_CFG

LIBS += -L$$AICORE_SDK_LIB_DIR -lAiCore
isEmpty(AICORE_NO_UI): LIBS += -lAiCoreUi

DEFINES += AICORE_USING_PREBUILT_SDK=1
'@
}

function New-SdkCMakeConfigContent {
    param([string[]]$IncludedConfigs)
    $hasRel = ($IncludedConfigs -contains 'Release')
    $hasDbg = ($IncludedConfigs -contains 'Debug')
    $lines = New-Object 'System.Collections.Generic.List[string]'
    $lines.Add('include(CMakeFindDependencyMacro)') | Out-Null
    $lines.Add('find_dependency(Qt6 REQUIRED COMPONENTS Core Gui Network Sql Xml Pdf)') | Out-Null
    $lines.Add('find_dependency(Qt6 QUIET COMPONENTS Widgets)') | Out-Null
    $lines.Add('') | Out-Null
    $lines.Add('get_filename_component(_AICORE_SDK_PREFIX "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)') | Out-Null
    $lines.Add('') | Out-Null
    $lines.Add('if(NOT TARGET AiCore::Core)') | Out-Null
    $lines.Add('    add_library(AiCore::Core SHARED IMPORTED)') | Out-Null
    $lines.Add('    set_target_properties(AiCore::Core PROPERTIES') | Out-Null
    $lines.Add('        INTERFACE_INCLUDE_DIRECTORIES "${_AICORE_SDK_PREFIX}/include/AiCore"') | Out-Null
    $lines.Add('        INTERFACE_LINK_LIBRARIES "Qt6::Core;Qt6::Gui;Qt6::Network;Qt6::Sql;Qt6::Xml;Qt6::Pdf"') | Out-Null
    $lines.Add('        INTERFACE_COMPILE_FEATURES "cxx_std_20"') | Out-Null
    $lines.Add('    )') | Out-Null
    if ($hasRel) {
        $lines.Add('    if(EXISTS "${_AICORE_SDK_PREFIX}/bin/release/AiCore.dll" AND EXISTS "${_AICORE_SDK_PREFIX}/lib/release/AiCore.lib")') | Out-Null
        $lines.Add('        set_property(TARGET AiCore::Core APPEND PROPERTY IMPORTED_CONFIGURATIONS RELEASE)') | Out-Null
        $lines.Add('        set_target_properties(AiCore::Core PROPERTIES') | Out-Null
        $lines.Add('            IMPORTED_LOCATION_RELEASE "${_AICORE_SDK_PREFIX}/bin/release/AiCore.dll"') | Out-Null
        $lines.Add('            IMPORTED_IMPLIB_RELEASE "${_AICORE_SDK_PREFIX}/lib/release/AiCore.lib"') | Out-Null
        $lines.Add('        )') | Out-Null
        $lines.Add('    endif()') | Out-Null
    }
    if ($hasDbg) {
        $lines.Add('    if(EXISTS "${_AICORE_SDK_PREFIX}/bin/debug/AiCore.dll" AND EXISTS "${_AICORE_SDK_PREFIX}/lib/debug/AiCore.lib")') | Out-Null
        $lines.Add('        set_property(TARGET AiCore::Core APPEND PROPERTY IMPORTED_CONFIGURATIONS DEBUG)') | Out-Null
        $lines.Add('        set_target_properties(AiCore::Core PROPERTIES') | Out-Null
        $lines.Add('            IMPORTED_LOCATION_DEBUG "${_AICORE_SDK_PREFIX}/bin/debug/AiCore.dll"') | Out-Null
        $lines.Add('            IMPORTED_IMPLIB_DEBUG "${_AICORE_SDK_PREFIX}/lib/debug/AiCore.lib"') | Out-Null
        $lines.Add('        )') | Out-Null
        $lines.Add('    endif()') | Out-Null
    }
    $lines.Add('    if(EXISTS "${_AICORE_SDK_PREFIX}/bin/release/AiCore.dll")') | Out-Null
    $lines.Add('        set_target_properties(AiCore::Core PROPERTIES MAP_IMPORTED_CONFIG_RELWITHDEBINFO RELEASE MAP_IMPORTED_CONFIG_MINSIZEREL RELEASE)') | Out-Null
    $lines.Add('    endif()') | Out-Null
    $lines.Add('endif()') | Out-Null
    $lines.Add('') | Out-Null
    $lines.Add('if(NOT TARGET AiCore::Ui AND Qt6Widgets_FOUND AND EXISTS "${_AICORE_SDK_PREFIX}/include/AiCoreUi/AiCoreUi_global.h")') | Out-Null
    $lines.Add('    add_library(AiCore::Ui SHARED IMPORTED)') | Out-Null
    $lines.Add('    set_target_properties(AiCore::Ui PROPERTIES') | Out-Null
    $lines.Add('        INTERFACE_INCLUDE_DIRECTORIES "${_AICORE_SDK_PREFIX}/include/AiCoreUi"') | Out-Null
    $lines.Add('        INTERFACE_LINK_LIBRARIES "AiCore::Core;Qt6::Core;Qt6::Gui;Qt6::Widgets;Qt6::Pdf"') | Out-Null
    $lines.Add('        INTERFACE_COMPILE_FEATURES "cxx_std_20"') | Out-Null
    $lines.Add('    )') | Out-Null
    if ($hasRel) {
        $lines.Add('    if(EXISTS "${_AICORE_SDK_PREFIX}/bin/release/AiCoreUi.dll" AND EXISTS "${_AICORE_SDK_PREFIX}/lib/release/AiCoreUi.lib")') | Out-Null
        $lines.Add('        set_property(TARGET AiCore::Ui APPEND PROPERTY IMPORTED_CONFIGURATIONS RELEASE)') | Out-Null
        $lines.Add('        set_target_properties(AiCore::Ui PROPERTIES') | Out-Null
        $lines.Add('            IMPORTED_LOCATION_RELEASE "${_AICORE_SDK_PREFIX}/bin/release/AiCoreUi.dll"') | Out-Null
        $lines.Add('            IMPORTED_IMPLIB_RELEASE "${_AICORE_SDK_PREFIX}/lib/release/AiCoreUi.lib"') | Out-Null
        $lines.Add('        )') | Out-Null
        $lines.Add('    endif()') | Out-Null
    }
    if ($hasDbg) {
        $lines.Add('    if(EXISTS "${_AICORE_SDK_PREFIX}/bin/debug/AiCoreUi.dll" AND EXISTS "${_AICORE_SDK_PREFIX}/lib/debug/AiCoreUi.lib")') | Out-Null
        $lines.Add('        set_property(TARGET AiCore::Ui APPEND PROPERTY IMPORTED_CONFIGURATIONS DEBUG)') | Out-Null
        $lines.Add('        set_target_properties(AiCore::Ui PROPERTIES') | Out-Null
        $lines.Add('            IMPORTED_LOCATION_DEBUG "${_AICORE_SDK_PREFIX}/bin/debug/AiCoreUi.dll"') | Out-Null
        $lines.Add('            IMPORTED_IMPLIB_DEBUG "${_AICORE_SDK_PREFIX}/lib/debug/AiCoreUi.lib"') | Out-Null
        $lines.Add('        )') | Out-Null
        $lines.Add('    endif()') | Out-Null
    }
    $lines.Add('    if(EXISTS "${_AICORE_SDK_PREFIX}/bin/release/AiCoreUi.dll")') | Out-Null
    $lines.Add('        set_target_properties(AiCore::Ui PROPERTIES MAP_IMPORTED_CONFIG_RELWITHDEBINFO RELEASE MAP_IMPORTED_CONFIG_MINSIZEREL RELEASE)') | Out-Null
    $lines.Add('    endif()') | Out-Null
    $lines.Add('endif()') | Out-Null
    return ($lines -join "`r`n")
}

function New-SdkCMakeVersionContent {
    param([string]$SemVer)
    $clean = ($SemVer -split '-')[0]
    $parts = $clean -split '\.'
    $maj = if ($parts.Count -ge 1 -and $parts[0] -match '^\d+$') { [int]$parts[0] } else { 1 }
    $min = if ($parts.Count -ge 2 -and $parts[1] -match '^\d+$') { [int]$parts[1] } else { 0 }
    $pat = if ($parts.Count -ge 3 -and $parts[2] -match '^\d+$') { [int]$parts[2] } else { 0 }
    return @"
set(PACKAGE_VERSION "$maj.$min.$pat")
if(PACKAGE_VERSION VERSION_LESS PACKAGE_FIND_VERSION)
    set(PACKAGE_VERSION_COMPATIBLE FALSE)
else()
    if("$maj" STREQUAL "`${PACKAGE_FIND_VERSION_MAJOR}")
        set(PACKAGE_VERSION_COMPATIBLE TRUE)
        if(PACKAGE_FIND_VERSION STREQUAL PACKAGE_VERSION)
            set(PACKAGE_VERSION_EXACT TRUE)
        endif()
    else()
        set(PACKAGE_VERSION_COMPATIBLE FALSE)
    endif()
endif()
"@
}

function Write-AndVerifySdkManifest {
    param([string]$Dir, [string[]]$IncludedConfigs)
    $rootNorm = $Dir.TrimEnd('\', '/')
    $manifestPath = Join-Path $Dir 'sdk_manifest.json'
    if (Test-Path -LiteralPath $manifestPath) {
        Remove-Item -LiteralPath $manifestPath -Force
    }

    $entries = New-Object 'System.Collections.Generic.List[object]'
    Get-ChildItem -LiteralPath $Dir -Recurse -File | Sort-Object FullName | ForEach-Object {
        $rel = $_.FullName.Substring($rootNorm.Length + 1).Replace('\', '/')
        $hash = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        $entries.Add([PSCustomObject]@{
            path = $rel
            size_bytes = [int64]$_.Length
            sha256 = $hash
        }) | Out-Null
    }

    $manifestObj = [PSCustomObject]@{
        schema_version = 1
        version = $Version
        abi_version = $abiVersion
        git_commit = $gitCommit
        built_at_utc = [DateTime]::UtcNow.ToString('o')
        compiler = 'msvc2022-x64'
        qt_version = $qtVersion
        cpp_std = 'c++20'
        net_tfm = $DwgFramework
        configs = @($IncludedConfigs | ForEach-Object { $_.ToLowerInvariant() })
        files_count = $entries.Count
        files = @($entries.ToArray())
    }
    Write-Utf8NoBom -Path $manifestPath -Content (ConvertTo-Json -InputObject $manifestObj -Depth 6)

    # Verify 100% SHA-256 match for every file recorded in sdk_manifest.json
    $loaded = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    if ([int]$loaded.files_count -ne $loaded.files.Count) {
        throw "sdk_manifest.json files_count mismatch in $Dir"
    }
    foreach ($entry in $loaded.files) {
        $diskPath = Join-Path $Dir ($entry.path.Replace('/', '\'))
        if (!(Test-Path -LiteralPath $diskPath)) {
            throw "Manifest entry missing on disk: $diskPath"
        }
        $actual = (Get-FileHash -LiteralPath $diskPath -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($actual -ne $entry.sha256) {
            throw "SHA-256 mismatch for $($entry.path): expected $($entry.sha256), got $actual"
        }
    }
    return $loaded.files_count
}

function Copy-SdkConfigPayload {
    param([string]$Cfg, [string]$DestRoot, [string]$BuildPath)
    $cfgLower = $Cfg.ToLowerInvariant()
    $binSrc = Join-Path $BuildPath "bin\$Cfg"
    $libSrc = Join-Path $BuildPath "lib\$Cfg"

    $dwgSrc = Join-Path $root "dwg_core\bin\$Cfg\$DwgFramework"
    if (!(Test-Path -LiteralPath (Join-Path $dwgSrc 'AiDwgCore.exe'))) {
        $altDwg = Join-Path $root "dwg_core\bin\$Cfg"
        if (Test-Path -LiteralPath (Join-Path $altDwg 'AiDwgCore.exe')) {
            $dwgSrc = $altDwg
        } else {
            throw "AiDwgCore.exe ($Cfg / $DwgFramework) not found at $dwgSrc"
        }
    }

    $binOut = Join-Path $DestRoot "bin\$cfgLower"
    $dwgOut = Join-Path $binOut 'AiDwgCore'
    $libOut = Join-Path $DestRoot "lib\$cfgLower"
    New-Item -Path $dwgOut -ItemType Directory -Force | Out-Null
    New-Item -Path $libOut -ItemType Directory -Force | Out-Null

    foreach ($dll in @('AiCore.dll', 'AiCoreUi.dll')) {
        $src = Join-Path $binSrc $dll
        if (!(Test-Path -LiteralPath $src)) {
            throw "Required SDK DLL missing: $src"
        }
        Copy-Item -LiteralPath $src -Destination (Join-Path $binOut $dll) -Force
    }

    foreach ($lib in @('AiCore.lib', 'AiCoreUi.lib')) {
        $src = Join-Path $libSrc $lib
        if (!(Test-Path -LiteralPath $src)) {
            throw "Required SDK import library missing: $src"
        }
        Copy-Item -LiteralPath $src -Destination (Join-Path $libOut $lib) -Force
    }

    foreach ($pdb in @('AiCore.pdb', 'AiCoreUi.pdb')) {
        $candidates = @(
            (Join-Path $binSrc $pdb),
            (Join-Path $libSrc $pdb)
        )
        $src = $candidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
        if (-not $src) {
            throw "Required SDK PDB missing for $Cfg ($pdb). Checked: $($candidates -join ', ')"
        }
        Copy-Item -LiteralPath $src -Destination (Join-Path $libOut $pdb) -Force
    }

    Copy-Item -Path (Join-Path $dwgSrc '*') -Destination $dwgOut -Recurse -Force
    if (!(Test-Path -LiteralPath (Join-Path $dwgOut 'AiDwgCore.exe'))) {
        throw "AiDwgCore.exe failed to copy into $dwgOut"
    }
}

$buildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }

$effParallel = if ($Parallel -gt 0) { $Parallel } else { [Math]::Min(16, [Math]::Max(2, [Environment]::ProcessorCount)) }

function Ensure-CMakeOnPath {
    $existing = Get-Command 'cmake.exe' -ErrorAction SilentlyContinue
    if ($existing -and $existing.Source) { return $existing.Source }
    $candidates = @('C:\Qt\Tools\CMake_64\bin\cmake.exe')
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $vsCmake = & $vswhere -latest -version '[17.0,)' -products '*' -find 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe' | Select-Object -First 1
        if ($vsCmake) { $candidates += $vsCmake }
    }
    foreach ($c in $candidates) {
        if ($c -and (Test-Path -LiteralPath $c)) {
            $dir = Split-Path -Parent $c
            $env:PATH = "$dir;$env:PATH"
            return $c
        }
    }
    throw 'cmake.exe not found on PATH or standard Qt/VS 2022 locations.'
}

function Find-DotNetSdkForSdk {
    $candidates = New-Object 'System.Collections.Generic.List[string]'
    foreach ($name in @('dotnet.exe', 'dotnet')) {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue
        if ($cmd -and $cmd.Source -and -not $candidates.Contains($cmd.Source)) { $candidates.Add($cmd.Source) | Out-Null }
    }
    foreach ($extra in @(
        (Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'dotnet\dotnet.exe'),
        (Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Microsoft\dotnet\dotnet.exe'),
        (Join-Path ([Environment]::GetFolderPath('UserProfile')) '.dotnet\dotnet.exe')
    )) {
        if ($extra -and (Test-Path -LiteralPath $extra) -and -not $candidates.Contains($extra)) { $candidates.Add($extra) | Out-Null }
    }
    foreach ($cand in $candidates) {
        $prev = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        try {
            $sdks = (& $cand --list-sdks 2>$null | Out-String).Trim()
            if ($LASTEXITCODE -eq 0 -and -not [string]::IsNullOrWhiteSpace($sdks)) { return $cand }
        } finally {
            $ErrorActionPreference = $prev
        }
    }
    return ''
}

if (-not $SkipBuild) {
    $vcVarsCheck = Resolve-VcVarsForSdk
    if (-not $vcVarsCheck) {
        Write-RunnerToolchainDiagnostics
        throw "Visual Studio MSVC x64 C++ build tools (vcvars64.bat) not found on '$env:COMPUTERNAME' (checked Community, Professional, Enterprise, BuildTools on C:\ and D:\)."
    }
    Write-Host "Using MSVC x64 environment: $vcVarsCheck"
    $null = Ensure-CMakeOnPath
    $msbuild = Resolve-MSBuildForSdk
    $gen = Resolve-CMakeGeneratorForSdk -Explicit $CMakeGenerator
    $dnExe = Find-DotNetSdkForSdk

    foreach ($cfg in $Configs) {
        Write-Host "==> Building AiDwgCore ($cfg / $DwgFramework)..."
        if ($dnExe) {
            if ($PackageSource) {
                & $dnExe restore (Join-Path $root 'dwg_core\AiDwgCore.csproj') --source $PackageSource --force -p:Platform=x64 "-p:TargetFrameworks=$DwgFramework" -p:NuGetAudit=false
                if ($LASTEXITCODE -ne 0) { throw "dotnet restore failed ($LASTEXITCODE)" }
            }
            $dnArgs = @('build', (Join-Path $root 'dwg_core\AiDwgCore.csproj'), '-c', $cfg, '-f', $DwgFramework, '-p:Platform=x64', "-p:TargetFrameworks=$DwgFramework", '-p:AiDwgCoreDeployDir=', '-p:NuGetAudit=false', '-v', 'minimal', '--nologo')
            if ($PackageSource) { $dnArgs += '--no-restore' }
            & $dnExe @dnArgs
            if ($LASTEXITCODE -ne 0) { throw "dotnet build $cfg ($DwgFramework) failed ($LASTEXITCODE)" }
        } else {
            if (-not $msbuild) {
                throw 'Neither .NET SDK (dotnet) nor MSBuild.exe (.NET Framework 4.8) found.'
            }
            $mbArgs = @(
                (Join-Path $root 'dwg_core\AiDwgCore.csproj'),
                '/restore', '/t:Build',
                "/p:Configuration=$cfg",
                '/p:Platform=x64',
                "/p:TargetFrameworks=$DwgFramework",
                '/p:AiDwgCoreDeployDir=',
                '/p:NuGetAudit=false',
                '/verbosity:minimal'
            )
            if ($PackageSource) { $mbArgs += "/p:RestoreSources=$PackageSource" }
            & $msbuild @mbArgs
            if ($LASTEXITCODE -ne 0) { throw "AiDwgCore $cfg ($DwgFramework) build failed ($LASTEXITCODE)" }
        }
    }

    Write-Host "==> Configuring CMake SDK build at $buildPath..."
    & cmake -S $root -B $buildPath -G $gen -A x64 -T host=x64 `
        "-DCMAKE_PREFIX_PATH=$QtRoot" `
        -DAICORE_BUILD_UI=ON `
        -DAICORE_BUILD_APP=OFF `
        -DAICORE_BUILD_CLI=ON `
        -DAICORE_BUILD_TESTS=ON `
        -DAICORE_BUILD_SHARED=ON
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }

    foreach ($cfg in $Configs) {
        Write-Host "==> Building AiCore + AiCoreUi ($cfg)..."
        $targets = @('AiCore', 'AiCoreUi')
        if (-not $SkipTests -and $cfg -eq 'Release') {
            $targets += @('AiCoreCheck', 'AiCoreSdkTests', 'AiCoreTests', 'AiCoreContractTests', 'AiCoreAgentTests', 'AiCoreSecurityTests', 'AiCoreUiTests')
        }
        & cmake --build $buildPath --config $cfg --target @targets --parallel $effParallel
        if ($LASTEXITCODE -ne 0) { throw "CMake build ($cfg) failed ($LASTEXITCODE)" }
    }
}

if (-not $SkipTests) {
    $savedPath = $env:PATH
    $savedPlugin = $env:QT_PLUGIN_PATH
    $savedQpa = $env:QT_QPA_PLATFORM
    $savedFontDir = $env:QT_QPA_FONTDIR
    $savedDwg = $env:AICORE_DWG_CORE
    $savedVerifyDwg = $env:AICORE_VERIFY_DWG_DIR
    $savedRequireDwg = $env:AICORE_REQUIRE_DWG_FIXTURES
    $savedContracts = $env:AICORE_CONTRACTS_DIR
    $savedFixtures = $env:AICORE_TEST_FIXTURES_DIR
    try {
        $env:PATH = "$(Join-Path $QtRoot 'bin');$savedPath"
        $env:QT_PLUGIN_PATH = Join-Path $QtRoot 'plugins'
        $env:QT_QPA_PLATFORM = 'offscreen'
        $env:QT_QPA_FONTDIR = 'C:\Windows\Fonts'

        $testCfg = if ($Configs -contains 'Release') { 'Release' } else { $Configs[0] }
        $dwgExe = Join-Path $root "dwg_core\bin\$testCfg\$DwgFramework\AiDwgCore.exe"
        if (!(Test-Path -LiteralPath $dwgExe)) {
            $dwgExe = Join-Path $root "dwg_core\bin\$testCfg\AiDwgCore.exe"
        }
        $env:AICORE_DWG_CORE = $dwgExe
        $env:AICORE_REQUIRE_DWG_FIXTURES = '1'
        $env:AICORE_CONTRACTS_DIR = Join-Path $root 'contracts'
        $env:AICORE_TEST_FIXTURES_DIR = Join-Path $root 'tests\fixtures'

        $tmpTest = Join-Path ([System.IO.Path]::GetTempPath()) ("AiCoreSdkSelfTest_" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
        New-Item -Path $tmpTest -ItemType Directory -Force | Out-Null
        try {
            $dwgSamplesDir = Join-Path $tmpTest 'dwg'
            $env:AICORE_VERIFY_DWG_DIR = $dwgSamplesDir
            Write-Host "==> Running AiDwgCore --self-test ($testCfg)..."
            $dwgJsonPath = Join-Path $tmpTest 'dwg.json'
            & $dwgExe --self-test --out-dir $dwgSamplesDir | Set-Content -LiteralPath $dwgJsonPath -Encoding UTF8
            if ($LASTEXITCODE -ne 0) { throw "AiDwgCore --self-test failed ($LASTEXITCODE)" }
            $dwgRep = Get-Content -LiteralPath $dwgJsonPath -Raw -Encoding UTF8 | ConvertFrom-Json
            if (-not $dwgRep.ok -or -not $dwgRep.result.all_passed) {
                throw 'AiDwgCore --self-test JSON did not report ok/all_passed'
            }

            foreach ($testExeName in @('AiCoreSdkTests.exe', 'AiCoreTests.exe', 'AiCoreSecurityTests.exe', 'AiCoreContractTests.exe', 'AiCoreAgentTests.exe', 'AiCoreUiTests.exe')) {
                $tExe = Join-Path $buildPath "bin\$testCfg\$testExeName"
                if (!(Test-Path -LiteralPath $tExe)) {
                    if ($testExeName -eq 'AiCoreSdkTests.exe') {
                        throw "Required SDK test binary missing: $tExe"
                    }
                    continue
                }
                Write-Host "==> Running $testExeName ($testCfg)..."
                & $tExe -v1
                if ($LASTEXITCODE -ne 0) { throw "$testExeName failed ($LASTEXITCODE)" }
            }
        } finally {
            if (Test-Path -LiteralPath $tmpTest) {
                Remove-Item -LiteralPath $tmpTest -Recurse -Force -ErrorAction SilentlyContinue
            }
        }
    } finally {
        $env:PATH = $savedPath
        if ($null -ne $savedPlugin) { $env:QT_PLUGIN_PATH = $savedPlugin } else { Remove-Item Env:QT_PLUGIN_PATH -ErrorAction SilentlyContinue }
        if ($null -ne $savedQpa) { $env:QT_QPA_PLATFORM = $savedQpa } else { Remove-Item Env:QT_QPA_PLATFORM -ErrorAction SilentlyContinue }
        if ($null -ne $savedFontDir) { $env:QT_QPA_FONTDIR = $savedFontDir } else { Remove-Item Env:QT_QPA_FONTDIR -ErrorAction SilentlyContinue }
        if ($null -ne $savedDwg) { $env:AICORE_DWG_CORE = $savedDwg } else { Remove-Item Env:AICORE_DWG_CORE -ErrorAction SilentlyContinue }
        if ($null -ne $savedVerifyDwg) { $env:AICORE_VERIFY_DWG_DIR = $savedVerifyDwg } else { Remove-Item Env:AICORE_VERIFY_DWG_DIR -ErrorAction SilentlyContinue }
        if ($null -ne $savedRequireDwg) { $env:AICORE_REQUIRE_DWG_FIXTURES = $savedRequireDwg } else { Remove-Item Env:AICORE_REQUIRE_DWG_FIXTURES -ErrorAction SilentlyContinue }
        if ($null -ne $savedContracts) { $env:AICORE_CONTRACTS_DIR = $savedContracts } else { Remove-Item Env:AICORE_CONTRACTS_DIR -ErrorAction SilentlyContinue }
        if ($null -ne $savedFixtures) { $env:AICORE_TEST_FIXTURES_DIR = $savedFixtures } else { Remove-Item Env:AICORE_TEST_FIXTURES_DIR -ErrorAction SilentlyContinue }
    }
}

$cmakeText = Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw -Encoding UTF8
$coreHeaders = Parse-CmakeListPaths -CmakeText $cmakeText -VarName 'AICORE_CORE_HEADERS'
$uiHeaders = Parse-CmakeListPaths -CmakeText $cmakeText -VarName 'AICORE_UI_HEADERS'

function Populate-SdkDirectory {
    param([string]$DestDir, [string[]]$DestConfigs)
    if (Test-Path -LiteralPath $DestDir) {
        Remove-Item -LiteralPath $DestDir -Recurse -Force
    }
    New-Item -Path $DestDir -ItemType Directory -Force | Out-Null

    foreach ($rel in $coreHeaders) {
        $sub = $rel.Substring('src/core/'.Length)
        $src = Join-Path $root ($rel.Replace('/', '\'))
        $dst = Join-Path (Join-Path $DestDir 'include\AiCore') ($sub.Replace('/', '\'))
        $dstParent = Split-Path -Parent $dst
        if (!(Test-Path -LiteralPath $dstParent)) { New-Item -Path $dstParent -ItemType Directory -Force | Out-Null }
        Copy-Item -LiteralPath $src -Destination $dst -Force
    }

    foreach ($rel in $uiHeaders) {
        $sub = $rel.Substring('src/ui/'.Length)
        $src = Join-Path $root ($rel.Replace('/', '\'))
        $dst = Join-Path (Join-Path $DestDir 'include\AiCoreUi') ($sub.Replace('/', '\'))
        $dstParent = Split-Path -Parent $dst
        if (!(Test-Path -LiteralPath $dstParent)) { New-Item -Path $dstParent -ItemType Directory -Force | Out-Null }
        Copy-Item -LiteralPath $src -Destination $dst -Force
    }

    $auditKitSrc = Join-Path $root 'tests\AiUiAuditKit.h'
    if (Test-Path -LiteralPath $auditKitSrc) {
        $auditKitDst = Join-Path $DestDir 'include\AiCoreUi\AiUiAuditKit.h'
        $auditKitParent = Split-Path -Parent $auditKitDst
        if (!(Test-Path -LiteralPath $auditKitParent)) { New-Item -Path $auditKitParent -ItemType Directory -Force | Out-Null }
        Copy-Item -LiteralPath $auditKitSrc -Destination $auditKitDst -Force
    }

    foreach ($cfg in $DestConfigs) {
        Copy-SdkConfigPayload -Cfg $cfg -DestRoot $DestDir -BuildPath $buildPath
    }

    Write-Utf8NoBom -Path (Join-Path $DestDir 'aicore_sdk.pri') -Content (New-SdkPriContent)
    Write-Utf8NoBom -Path (Join-Path $DestDir 'cmake\AiCoreConfig.cmake') -Content (New-SdkCMakeConfigContent -IncludedConfigs $DestConfigs)
    Write-Utf8NoBom -Path (Join-Path $DestDir 'cmake\AiCoreConfigVersion.cmake') -Content (New-SdkCMakeVersionContent -SemVer $Version)

    $count = Write-AndVerifySdkManifest -Dir $DestDir -IncludedConfigs $DestConfigs
    return $count
}

$fullCount = Populate-SdkDirectory -DestDir $OutDir -DestConfigs $Configs
Write-Output "AiCore SDK packaged cleanly at: $OutDir (configs: $($Configs -join ','), files: $fullCount, qt: $qtVersion, abi: $abiVersion, tfm: $DwgFramework)"

if ($ZipPath) {
    $zipParent = Split-Path -Parent $ZipPath
    if ($zipParent -and !(Test-Path -LiteralPath $zipParent)) {
        New-Item -Path $zipParent -ItemType Directory -Force | Out-Null
    }
    if (Test-Path -LiteralPath $ZipPath) { Remove-Item -LiteralPath $ZipPath -Force }
    Compress-Archive -Path (Join-Path $OutDir '*') -DestinationPath $ZipPath -Force
    Write-Output "Created full SDK archive: $ZipPath"
}

if ($SplitArchives) {
    $parentOut = Split-Path -Parent $OutDir
    if (-not $parentOut) { $parentOut = $root }
    foreach ($cfg in $Configs) {
        $cfgLower = $cfg.ToLowerInvariant()
        $stageDir = Join-Path $parentOut ("AiCoreSDK-$Version-win64-msvc2022-qt$qtVersion-$cfgLower")
        $archivePath = Join-Path $parentOut ("AiCoreSDK-$Version-win64-msvc2022-qt$qtVersion-$cfgLower.zip")
        $cfgCount = Populate-SdkDirectory -DestDir $stageDir -DestConfigs @($cfg)
        if (Test-Path -LiteralPath $archivePath) { Remove-Item -LiteralPath $archivePath -Force }
        Compress-Archive -Path (Join-Path $stageDir '*') -DestinationPath $archivePath -Force
        Write-Output "Created split SDK archive: $archivePath (files: $cfgCount)"
    }
}
