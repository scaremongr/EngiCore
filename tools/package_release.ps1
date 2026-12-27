# Windows PowerShell 5.1+ / VS 2022+ x64. Packages hardened portable AiEngineer / AiCoreCheck bundles
# runnable on clean Windows 10/11 without Qt, Visual Studio, Python, or .NET 8 Runtime.
param(
    [string]$Version = '1.0.0-pilot.1',
    [string]$OutDir = '',
    [string]$QtRoot = 'C:\Qt\6.10.1\msvc2022_64',
    [string]$BuildDir = 'build_cmake',
    [bool]$IncludeGui = $true,
    [string]$DwgFramework = 'net48',
    [string]$ZipPath = '',
    [switch]$HeadlessOnly,
    [switch]$SmokeTestBundle
)

$ErrorActionPreference = 'Stop'
if ($HeadlessOnly) {
    $IncludeGui = $false
}

$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if (-not $OutDir) {
    $bundlePrefix = if ($IncludeGui) { "AiEngineer-$Version-win64-portable" } else { "AiCoreCheck-$Version-win64-cli-mcp" }
    $OutDir = Join-Path $root ("artifacts\release\$bundlePrefix")
} elseif (-not [System.IO.Path]::IsPathRooted($OutDir)) {
    $OutDir = Join-Path $root $OutDir
}
if ($ZipPath -and (-not [System.IO.Path]::IsPathRooted($ZipPath))) {
    $ZipPath = Join-Path $root $ZipPath
}

$QtRoot = (Resolve-Path -LiteralPath $QtRoot).Path
$binSrc = Join-Path (Join-Path $root $BuildDir) 'bin\Release'

# Prefer requested DwgFramework first (defaults to self-contained net48 for clean Windows 10/11)
$dwgCandidates = @(
    (Join-Path $root "dwg_core\bin\Release\$DwgFramework"),
    (Join-Path $root 'dwg_core\bin\Release\net48'),
    (Join-Path $root 'dwg_core\bin\Release\net8.0'),
    (Join-Path $root 'dwg_core\bin\Release')
) | Select-Object -Unique
$dwgSrc = $dwgCandidates | Where-Object { Test-Path -LiteralPath (Join-Path $_ 'AiDwgCore.exe') } | Select-Object -First 1

if (!(Test-Path -LiteralPath (Join-Path $binSrc 'AiCoreCheck.exe'))) {
    throw "AiCoreCheck.exe not found in $binSrc. Build Release binaries first."
}
if (-not $dwgSrc) {
    throw "AiDwgCore.exe not found in dwg_core\bin\Release\{$DwgFramework,net48,net8.0}."
}
$hasGuiExe = Test-Path -LiteralPath (Join-Path $binSrc 'AiEngineer.exe')
if ($IncludeGui -and -not $hasGuiExe) {
    throw "AiEngineer.exe not found in $binSrc while -IncludeGui=$true."
}

if (Test-Path -LiteralPath $OutDir) {
    Remove-Item -LiteralPath $OutDir -Recurse -Force
}

$binOut = Join-Path $OutDir 'bin'
$dwgOut = Join-Path $binOut 'AiDwgCore'
$docsOut = Join-Path $OutDir 'docs'
New-Item -Path $binOut -ItemType Directory -Force | Out-Null
New-Item -Path $dwgOut -ItemType Directory -Force | Out-Null
New-Item -Path $docsOut -ItemType Directory -Force | Out-Null

# 1. Copy AiCore binaries
$coreFiles = @('AiCore.dll', 'AiCoreCheck.exe')
if ($IncludeGui) {
    $coreFiles += @('AiCoreUi.dll', 'AiEngineer.exe')
}
foreach ($f in $coreFiles) {
    Copy-Item -LiteralPath (Join-Path $binSrc $f) -Destination (Join-Path $binOut $f) -Force
}

# 2. Copy AiDwgCore bundle into bin\AiDwgCore (matched by AiDwgEngine::findDwgCoreExe automatically)
Copy-Item -Path (Join-Path $dwgSrc '*') -Destination $dwgOut -Recurse -Force
$resolvedDwgTfm = Split-Path -Leaf $dwgSrc
Write-Host "Bundled AiDwgCore from: $dwgSrc (requested: $DwgFramework)"

# 3. Deploy Qt runtime dependencies via windeployqt (+ compiler runtime)
$windeployqt = Join-Path $QtRoot 'bin\windeployqt.exe'
$qtBin = Join-Path $QtRoot 'bin'
$qtPlugins = Join-Path $QtRoot 'plugins'
$prevPath = $env:PATH
try {
    $env:PATH = "$qtBin;$env:PATH"
    if (Test-Path -LiteralPath $windeployqt) {
        $deployTargets = @((Join-Path $binOut 'AiCoreCheck.exe'), (Join-Path $binOut 'AiCore.dll'))
        if ($IncludeGui) {
            $deployTargets += @((Join-Path $binOut 'AiEngineer.exe'), (Join-Path $binOut 'AiCoreUi.dll'))
        }
        foreach ($dt in $deployTargets) {
            & $windeployqt --release --compiler-runtime --no-translations --no-opengl-sw --no-system-d3d-compiler --dir $binOut $dt | Out-Null
            if ($LASTEXITCODE -ne 0) {
                throw "windeployqt failed for $dt with exit code $LASTEXITCODE"
            }
        }
    }
} finally {
    $env:PATH = $prevPath
}

# Force-copy & assert required Qt6 DLLs
$requiredQtDlls = @('Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Network.dll', 'Qt6Pdf.dll', 'Qt6Sql.dll', 'Qt6Xml.dll')
if ($IncludeGui) { $requiredQtDlls += 'Qt6Widgets.dll' }
foreach ($qd in $requiredQtDlls) {
    $srcDll = Join-Path $qtBin $qd
    $dstDll = Join-Path $binOut $qd
    if ((Test-Path -LiteralPath $srcDll) -and !(Test-Path -LiteralPath $dstDll)) {
        Copy-Item -LiteralPath $srcDll -Destination $dstDll -Force
    }
    if (!(Test-Path -LiteralPath $dstDll)) {
        throw "Required Qt6 runtime DLL missing from bundle: $dstDll"
    }
}
foreach ($optDll in @('Qt6Svg.dll')) {
    $srcDll = Join-Path $qtBin $optDll
    $dstDll = Join-Path $binOut $optDll
    if ((Test-Path -LiteralPath $srcDll) -and !(Test-Path -LiteralPath $dstDll)) {
        Copy-Item -LiteralPath $srcDll -Destination $dstDll -Force
    }
}

# Force-copy & assert critical Qt6 plugins (TLS/Schannel for HTTPS, SQLite FTS5, JPEG/SVG/ICO Vision, Platforms, Styles)
$requiredPlugins = @(
    'platforms\qwindows.dll',
    'platforms\qoffscreen.dll',
    'tls\qschannelbackend.dll',
    'sqldrivers\qsqlite.dll',
    'imageformats\qjpeg.dll',
    'imageformats\qtiff.dll',
    'imageformats\qico.dll'
)
$optionalPlugins = @(
    'tls\qopensslbackend.dll',
    'imageformats\qsvg.dll',
    'iconengines\qsvgicon.dll'
)
if ($IncludeGui) {
    $optionalPlugins += 'styles\qmodernwindowsstyle.dll'
}

foreach ($relPlugin in $requiredPlugins) {
    $pSrc = Join-Path $qtPlugins $relPlugin
    $pDst = Join-Path $binOut $relPlugin
    $pDir = Split-Path -Parent $pDst
    if (!(Test-Path -LiteralPath $pDir)) { New-Item -Path $pDir -ItemType Directory -Force | Out-Null }
    if ((Test-Path -LiteralPath $pSrc) -and !(Test-Path -LiteralPath $pDst)) {
        Copy-Item -LiteralPath $pSrc -Destination $pDst -Force
    }
    if (!(Test-Path -LiteralPath $pDst)) {
        throw "Required Qt6 plugin missing from bundle: $pDst (expected source: $pSrc)"
    }
}
foreach ($relPlugin in $optionalPlugins) {
    $pSrc = Join-Path $qtPlugins $relPlugin
    $pDst = Join-Path $binOut $relPlugin
    $pDir = Split-Path -Parent $pDst
    if (Test-Path -LiteralPath $pSrc) {
        if (!(Test-Path -LiteralPath $pDir)) { New-Item -Path $pDir -ItemType Directory -Force | Out-Null }
        if (!(Test-Path -LiteralPath $pDst)) {
            Copy-Item -LiteralPath $pSrc -Destination $pDst -Force
        }
    }
}

# Ensure VC++ CRT runtime DLLs are bundled (fallback from VS Redist via vswhere or System32)
$crtDlls = @('vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll', 'concrt140.dll')
$crtSearchDirs = New-Object 'System.Collections.Generic.List[string]'
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
if (Test-Path -LiteralPath $vswhere) {
    $vsInst = & $vswhere -latest -version '[17.0,)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    if ($vsInst) {
        $redistRoot = Join-Path $vsInst 'VC\Redist\MSVC'
        if (Test-Path -LiteralPath $redistRoot) {
            Get-ChildItem -LiteralPath $redistRoot -Directory | Sort-Object Name -Descending | ForEach-Object {
                Get-ChildItem -LiteralPath (Join-Path $_.FullName 'x64') -Directory -Filter 'Microsoft.VC*.CRT' -ErrorAction SilentlyContinue | ForEach-Object {
                    $crtSearchDirs.Add($_.FullName) | Out-Null
                }
            }
        }
    }
}
$sys32 = Join-Path $env:WINDIR 'System32'
if (Test-Path -LiteralPath $sys32) {
    $crtSearchDirs.Add($sys32) | Out-Null
}
foreach ($crt in $crtDlls) {
    $dstCrt = Join-Path $binOut $crt
    if (Test-Path -LiteralPath $dstCrt) { continue }
    foreach ($sDir in $crtSearchDirs) {
        $cand = Join-Path $sDir $crt
        if (Test-Path -LiteralPath $cand) {
            Copy-Item -LiteralPath $cand -Destination $dstCrt -Force
            break
        }
    }
}
foreach ($reqCrt in @('vcruntime140.dll', 'msvcp140.dll')) {
    if (!(Test-Path -LiteralPath (Join-Path $binOut $reqCrt))) {
        throw "Required VC++ runtime DLL missing from bundle: $reqCrt"
    }
}

# 4. Copy demo projects (GUI bundle), release docs, QUICKSTART.md, root launchers, START_HERE_RU.txt & VERSION.txt
$demoProjects = @('house_2f_pilot', 'mech_reducer_eskd_iso', 'mep_power_and_hvac')
if ($IncludeGui) {
    foreach ($demo in $demoProjects) {
        $demoSrc = Join-Path (Join-Path $root 'examples') $demo
        if (!(Test-Path -LiteralPath $demoSrc)) {
            throw "Required demo project missing from repository: $demoSrc"
        }
        $demoDst = Join-Path (Join-Path $OutDir 'examples') $demo
        New-Item -Path $demoDst -ItemType Directory -Force | Out-Null
        $demoRootNorm = $demoSrc.TrimEnd('\', '/')
        Get-ChildItem -LiteralPath $demoSrc -Recurse -File | ForEach-Object {
            $rel = $_.FullName.Substring($demoRootNorm.Length + 1)
            if ($rel -match '(^|[\\/])(\.git|build[^\\/]*|artifacts)([\\/]|$)' -or $rel -match '\.(tmp|bak)$') {
                return
            }
            $dstFile = Join-Path $demoDst $rel
            $dstDir = Split-Path -Parent $dstFile
            if (!(Test-Path -LiteralPath $dstDir)) { New-Item -Path $dstDir -ItemType Directory -Force | Out-Null }
            Copy-Item -LiteralPath $_.FullName -Destination $dstFile -Force
        }
    }
}

$docList = @(
    'RELEASE_NOTES_1.0.0.md',
    'RELEASE_NOTES_1.0.0_PILOT.md',
    'THIRD_PARTY_LICENSES.md',
    'USER_QUICKSTART.md',
    'PILOT_PROTOCOL_C03.md',
    'CLI_CHECK_CONTRACT.md'
)
foreach ($d in $docList) {
    $dPath = Join-Path (Join-Path $root 'docs') $d
    if (Test-Path -LiteralPath $dPath) {
        Copy-Item -LiteralPath $dPath -Destination (Join-Path $docsOut $d) -Force
    }
}

# Quickstart in the bundle root: first file a user opens after unpacking
Copy-Item -LiteralPath (Join-Path $root 'docs\USER_QUICKSTART.md') -Destination (Join-Path $OutDir 'QUICKSTART.md') -Force

$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

# Root launchers (.cmd)
if ($IncludeGui) {
    $guiLauncher = @(
        '@echo off',
        'setlocal',
        'start "" "%~dp0bin\AiEngineer.exe" %*'
    ) -join "`r`n"
    [System.IO.File]::WriteAllText((Join-Path $OutDir 'AiEngineer.cmd'), $guiLauncher, $utf8NoBom)
}
$cliLauncher = @(
    '@echo off',
    'setlocal',
    '"%~dp0bin\AiCoreCheck.exe" %*'
) -join "`r`n"
[System.IO.File]::WriteAllText((Join-Path $OutDir 'AiCoreCheck.cmd'), $cliLauncher, $utf8NoBom)

$startHereList = @(
    "AiEngineer / AiCoreCheck - Portable Release $Version (Windows x64)",
    "================================================================",
    "",
    "1. Автономная работа:",
    "   Этот архив НЕ требует установки Qt, Visual Studio, Python или .NET 8 SDK.",
    "   Для работы DWG-движка используется встроенный AiDwgCore ($resolvedDwgTfm).",
    ""
)
if ($IncludeGui) {
    $startHereList += @(
        "2. Быстрый старт (GUI):",
        "   - Запустите AiEngineer.cmd двойным кликом.",
        "   - Для работы без сети:  AiEngineer.cmd --local-pilot",
        "   - Демо-проекты с готовыми запросами (README.md в каждой папке):",
        "       examples\house_2f_pilot\          двухэтажный дом",
        "       examples\mech_reducer_eskd_iso\   привод с редуктором, ЕСКД и ISO",
        "       examples\mep_power_and_hvac\      электроснабжение и вентиляция",
        ""
    )
} else {
    $startHereList += @(
        "2. Приложение с окном:",
        "   В этом архиве только консольная программа. Приложение AiEngineer",
        "   и демо-проекты входят в архив AiEngineer-*-win64-portable.zip.",
        ""
    )
}
$startHereList += @(
    "3. Быстрый старт (CLI и MCP-сервер для агентов):",
    "   - Проверка версии:      AiCoreCheck.cmd --version",
    "   - Сверка комплекта:     AiCoreCheck.cmd --input manifest.json --out out_dir",
    "   - Запуск MCP (stdio):   AiCoreCheck.cmd --mcp --workspace <папка>",
    "",
    "4. Подробная инструкция:",
    "   QUICKSTART.md"
)
$startHereLines = $startHereList -join "`r`n"
[System.IO.File]::WriteAllText((Join-Path $OutDir 'START_HERE_RU.txt'), $startHereLines, $utf8NoBom)

$gitRev = ''
try { $gitRev = (& git -C $root rev-parse --short HEAD 2>$null | Out-String).Trim() } catch {}
$verContent = @(
    "version=$Version",
    "git_commit=$gitRev",
    "build_dir=$BuildDir",
    "include_gui=$IncludeGui",
    "dwg_framework=$resolvedDwgTfm",
    "built_at_utc=$([DateTime]::UtcNow.ToString('o'))"
) -join "`r`n"
[System.IO.File]::WriteAllText((Join-Path $OutDir 'VERSION.txt'), $verContent, $utf8NoBom)

# 5. Generate manifest_sha256.json
$outRoot = $OutDir.TrimEnd('\', '/')
$entries = New-Object 'System.Collections.Generic.List[object]'
Get-ChildItem -LiteralPath $OutDir -Recurse -File | Sort-Object FullName | ForEach-Object {
    if ($_.Name -eq 'manifest_sha256.json') { return }
    $rel = $_.FullName.Substring($outRoot.Length + 1).Replace('\', '/')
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
    git_commit = $gitRev
    include_gui = [bool]$IncludeGui
    dwg_framework = $resolvedDwgTfm
    files_count = $entries.Count
    files = @($entries.ToArray())
}
$manifestJson = ConvertTo-Json -InputObject $manifestObj -Depth 5
[System.IO.File]::WriteAllText((Join-Path $OutDir 'manifest_sha256.json'), $manifestJson, $utf8NoBom)

# 6. Hardened isolated portable smoke test (strip Qt, MSVC, and .NET from PATH!)
if ($SmokeTestBundle) {
    $savedPath = $env:PATH
    $savedPluginPath = $env:QT_PLUGIN_PATH
    $savedQpa = $env:QT_QPA_PLATFORM
    $savedCore = $env:AICORE_DWG_CORE
    $savedLegacyCore = $env:VPROJECT_AI_DWG_CORE
    $smokeTemp = Join-Path ([System.IO.Path]::GetTempPath()) ("AiCoreBundleSmoke_" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -Path $smokeTemp -ItemType Directory -Force | Out-Null

    try {
        # Strip Qt, Visual Studio/MSVC, and dotnet directories from PATH so only bundled DLLs + OS DLLs resolve
        $qtNorm = [System.IO.Path]::GetFullPath($QtRoot).TrimEnd('\').ToLowerInvariant()
        $cleanPathParts = ($savedPath -split ';') | Where-Object {
            $seg = $_.Trim()
            if (-not $seg) { return $false }
            $low = $seg.ToLowerInvariant()
            if ($low.Contains($qtNorm)) { return $false }
            if ($low -match '\\qt\\') { return $false }
            if ($low -match 'microsoft visual studio') { return $false }
            if ($low -match '\\vc\\tools\\') { return $false }
            if ($low -match '\\dotnet(\\|$)') { return $false }
            return $true
        }
        $env:PATH = ($cleanPathParts -join ';')
        Remove-Item Env:QT_PLUGIN_PATH -ErrorAction SilentlyContinue
        Remove-Item Env:AICORE_DWG_CORE -ErrorAction SilentlyContinue
        Remove-Item Env:VPROJECT_AI_DWG_CORE -ErrorAction SilentlyContinue
        $env:QT_QPA_PLATFORM = 'offscreen'

        # Check 1: manifest_sha256.json integrity (100% of files)
        Write-Host '==> [Smoke 1/6] Verifying manifest_sha256.json integrity...'
        $manifestData = Get-Content -LiteralPath (Join-Path $OutDir 'manifest_sha256.json') -Raw -Encoding UTF8 | ConvertFrom-Json
        if ([int]$manifestData.files_count -ne $manifestData.files.Count) {
            throw "Manifest files_count ($($manifestData.files_count)) != actual files array length ($($manifestData.files.Count))"
        }
        foreach ($mEntry in $manifestData.files) {
            $diskPath = Join-Path $OutDir ($mEntry.path.Replace('/', '\'))
            if (!(Test-Path -LiteralPath $diskPath)) {
                throw "Manifest entry missing on disk: $diskPath"
            }
            $actualHash = (Get-FileHash -LiteralPath $diskPath -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($actualHash -ne $mEntry.sha256) {
                throw "SHA-256 mismatch for $($mEntry.path): expected $($mEntry.sha256), got $actualHash"
            }
        }
        $requiredEntries = @('bin/AiCoreCheck.exe', 'bin/AiDwgCore/AiDwgCore.exe', 'bin/tls/qschannelbackend.dll', 'bin/sqldrivers/qsqlite.dll', 'bin/imageformats/qjpeg.dll', 'START_HERE_RU.txt', 'VERSION.txt', 'QUICKSTART.md', 'docs/RELEASE_NOTES_1.0.0.md')
        if ($IncludeGui) {
            $requiredEntries += @(
                'examples/house_2f_pilot/README.md',
                'examples/house_2f_pilot/00_Brief/project_twin.example.json',
                'examples/mech_reducer_eskd_iso/README.md',
                'examples/mech_reducer_eskd_iso/project_twin.json',
                'examples/mech_reducer_eskd_iso/01_Model/drive_unit_reference.step',
                'examples/mep_power_and_hvac/README.md',
                'examples/mep_power_and_hvac/01_Data/electrical_loads.json'
            )
        }
        foreach ($reqRel in $requiredEntries) {
            if ($null -eq ($manifestData.files | Where-Object { $_.path -eq $reqRel } | Select-Object -First 1)) {
                throw "Missing required payload entry in manifest_sha256.json: $reqRel"
            }
        }
        if ($null -ne ($manifestData.files | Where-Object { $_.path -like 'examples/sdk_dms_host_sample/*' } | Select-Object -First 1)) {
            throw 'SDK developer sample examples/sdk_dms_host_sample must not ship in the end-user bundle.'
        }

        # Check 2: In-process runtime capabilities probe (TLS/Schannel, QSQLITE+FTS5, JPEG encode) under stripped PATH
        Write-Host '==> [Smoke 2/6] Probing TLS, SQLite FTS5, and JPEG plugins in isolated bundle copy...'
        $sdkTestSrc = Join-Path $binSrc 'AiCoreSdkTests.exe'
        $qtTestDll = Join-Path $qtBin 'Qt6Test.dll'
        if (!(Test-Path -LiteralPath $sdkTestSrc) -or !(Test-Path -LiteralPath $qtTestDll)) {
            throw "Cannot run plugin probe: missing AiCoreSdkTests.exe ($sdkTestSrc) or Qt6Test.dll ($qtTestDll)."
        }
        $probeBin = Join-Path $smokeTemp 'probe_bin'
        Copy-Item -LiteralPath $binOut -Destination $probeBin -Recurse -Force
        Copy-Item -LiteralPath $sdkTestSrc -Destination (Join-Path $probeBin 'AiCoreSdkTests.exe') -Force
        Copy-Item -LiteralPath $qtTestDll -Destination (Join-Path $probeBin 'Qt6Test.dll') -Force
        if (-not $IncludeGui) {
            foreach ($extraPair in @(
                @{ Src = (Join-Path $binSrc 'AiCoreUi.dll'); Dst = (Join-Path $probeBin 'AiCoreUi.dll') },
                @{ Src = (Join-Path $qtBin 'Qt6Widgets.dll'); Dst = (Join-Path $probeBin 'Qt6Widgets.dll') }
            )) {
                if ((Test-Path -LiteralPath $extraPair.Src) -and !(Test-Path -LiteralPath $extraPair.Dst)) {
                    Copy-Item -LiteralPath $extraPair.Src -Destination $extraPair.Dst -Force
                }
            }
        }
        $probeProc = Start-Process -FilePath (Join-Path $probeBin 'AiCoreSdkTests.exe') `
            -ArgumentList @('testRuntimeCapabilitiesProbe') -WorkingDirectory $probeBin -Wait -PassThru -NoNewWindow
        if ($probeProc.ExitCode -ne 0) {
            throw "Isolated bundle plugin probe (TLS/SQLite-FTS5/JPEG) failed with exit code $($probeProc.ExitCode)"
        }

        # Check 3: Bundled AiDwgCore.exe --self-test
        Write-Host '==> [Smoke 3/6] Running bundled AiDwgCore.exe --self-test...'
        $bundledDwg = Join-Path $dwgOut 'AiDwgCore.exe'
        $dwgSelfOut = Join-Path $smokeTemp 'dwg_bundle.json'
        $dwgSelfErr = Join-Path $smokeTemp 'dwg_bundle.err'
        $dwgOutDir = Join-Path $smokeTemp 'dwg'
        New-Item -Path $dwgOutDir -ItemType Directory -Force | Out-Null
        # Run from $dwgOutDir (same drive as --out-dir) to test external CWD invocation and avoid
        # upstream dwg_core/Rendering/ShxFontReader.cs:98 splitting AICORE_SHX_DIRS on ':' across drives on Windows.
        $dwgProc = Start-Process -FilePath $bundledDwg -ArgumentList @('--self-test', '--out-dir', $dwgOutDir) `
            -WorkingDirectory $dwgOutDir -RedirectStandardOutput $dwgSelfOut -RedirectStandardError $dwgSelfErr -Wait -PassThru -NoNewWindow
        if ($dwgProc.ExitCode -ne 0 -or !(Test-Path -LiteralPath $dwgSelfOut)) {
            $dwgOutTxt = if (Test-Path -LiteralPath $dwgSelfOut) { Get-Content -LiteralPath $dwgSelfOut -Raw -Encoding UTF8 } else { '' }
            $dwgErrTxt = if (Test-Path -LiteralPath $dwgSelfErr) { Get-Content -LiteralPath $dwgSelfErr -Raw -Encoding UTF8 } else { '' }
            if ($dwgOutTxt.Length -gt 4000) { $dwgOutTxt = $dwgOutTxt.Substring(0, 4000) + "`n... (truncated)" }
            if ($dwgErrTxt.Length -gt 4000) { $dwgErrTxt = $dwgErrTxt.Substring(0, 4000) + "`n... (truncated)" }
            Write-Host "    [Smoke 3/6] AiDwgCore STDOUT:`n$dwgOutTxt"
            Write-Host "    [Smoke 3/6] AiDwgCore STDERR:`n$dwgErrTxt"
            throw "Bundled AiDwgCore.exe --self-test failed with exit code $($dwgProc.ExitCode)"
        }
        $dwgRaw = Get-Content -LiteralPath $dwgSelfOut -Raw -Encoding UTF8
        $dwgJson = $dwgRaw | ConvertFrom-Json
        if (-not $dwgJson.ok -or -not $dwgJson.result.all_passed) {
            $dwgErrTxt = if (Test-Path -LiteralPath $dwgSelfErr) { Get-Content -LiteralPath $dwgSelfErr -Raw -Encoding UTF8 } else { '' }
            $dwgPreview = if ($dwgRaw.Length -gt 4000) { $dwgRaw.Substring(0, 4000) + "`n... (truncated)" } else { $dwgRaw }
            Write-Host "    [Smoke 3/6] AiDwgCore STDOUT:`n$dwgPreview"
            Write-Host "    [Smoke 3/6] AiDwgCore STDERR:`n$dwgErrTxt"
            throw 'Bundled AiDwgCore.exe --self-test JSON did not report ok/all_passed'
        }

        # Check 4: Portable AiCoreCheck.exe --version and --input manifest check
        Write-Host '==> [Smoke 4/6] Running portable AiCoreCheck.exe --version & manifest check...'
        $cli = Join-Path $binOut 'AiCoreCheck.exe'
        $verOut = Join-Path $smokeTemp 'cli_ver.out'
        $verErr = Join-Path $smokeTemp 'cli_ver.err'
        $verProc = Start-Process -FilePath $cli -ArgumentList @('--version') `
            -WorkingDirectory $binOut -RedirectStandardOutput $verOut -RedirectStandardError $verErr -Wait -PassThru -NoNewWindow
        if ($verProc.ExitCode -ne 0) {
            $vOutTxt = if (Test-Path -LiteralPath $verOut) { Get-Content -LiteralPath $verOut -Raw -Encoding UTF8 } else { '' }
            $vErrTxt = if (Test-Path -LiteralPath $verErr) { Get-Content -LiteralPath $verErr -Raw -Encoding UTF8 } else { '' }
            Write-Host "    [Smoke 4/6] --version STDOUT:`n$vOutTxt"
            Write-Host "    [Smoke 4/6] --version STDERR:`n$vErrTxt"
            throw "Portable AiCoreCheck.exe --version failed with exit code $($verProc.ExitCode)"
        }
        $smokeManifest = Join-Path $smokeTemp 'smoke_manifest.json'
        $smokeOut = Join-Path $smokeTemp 'out'
        $chkOut = Join-Path $smokeTemp 'cli_chk.out'
        $chkErr = Join-Path $smokeTemp 'cli_chk.err'
        $mObj = [PSCustomObject]@{
            schema_version = 1
            current = @((Join-Path $smokeTemp 'missing_spec.xlsx'))
        }
        [System.IO.File]::WriteAllText($smokeManifest, (ConvertTo-Json -InputObject $mObj -Depth 4), $utf8NoBom)
        $chkProc = Start-Process -FilePath $cli -ArgumentList @('--input', $smokeManifest, '--out', $smokeOut) `
            -WorkingDirectory $binOut -RedirectStandardOutput $chkOut -RedirectStandardError $chkErr -Wait -PassThru -NoNewWindow
        if ($chkProc.ExitCode -ne 20) {
            $cOutTxt = if (Test-Path -LiteralPath $chkOut) { Get-Content -LiteralPath $chkOut -Raw -Encoding UTF8 } else { '' }
            $cErrTxt = if (Test-Path -LiteralPath $chkErr) { Get-Content -LiteralPath $chkErr -Raw -Encoding UTF8 } else { '' }
            Write-Host "    [Smoke 4/6] --input STDOUT:`n$cOutTxt"
            Write-Host "    [Smoke 4/6] --input STDERR:`n$cErrTxt"
            throw "Portable AiCoreCheck.exe incomplete smoke check returned $($chkProc.ExitCode), expected 20"
        }
        if (!(Test-Path -LiteralPath (Join-Path $smokeOut 'register.json'))) {
            $cOutTxt = if (Test-Path -LiteralPath $chkOut) { Get-Content -LiteralPath $chkOut -Raw -Encoding UTF8 } else { '' }
            $cErrTxt = if (Test-Path -LiteralPath $chkErr) { Get-Content -LiteralPath $chkErr -Raw -Encoding UTF8 } else { '' }
            Write-Host "    [Smoke 4/6] --input STDOUT:`n$cOutTxt"
            Write-Host "    [Smoke 4/6] --input STDERR:`n$cErrTxt"
            throw 'Portable AiCoreCheck.exe did not write register.json'
        }

        # Check 5: Portable AiCoreCheck.exe --mcp JSON-RPC stdio handshake (initialize + tools/list)
        Write-Host '==> [Smoke 5/6] Running AiCoreCheck.exe --mcp JSON-RPC handshake...'
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $cli
        $psi.Arguments = '--mcp --mode readonly'
        $psi.WorkingDirectory = $binOut
        $psi.RedirectStandardInput = $true
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $psi.UseShellExecute = $false
        $psi.CreateNoWindow = $true
        $mcpProc = [System.Diagnostics.Process]::Start($psi)
        try {
            $initReq = '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"bundle-smoke","version":"1.0"}}}'
            $listReq = '{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}'
            $mcpProc.StandardInput.WriteLine($initReq)
            $mcpProc.StandardInput.Flush()
            $initLine = $mcpProc.StandardOutput.ReadLine()
            if ([string]::IsNullOrWhiteSpace($initLine)) {
                throw "MCP server returned empty response for initialize. stderr=$($mcpProc.StandardError.ReadToEnd())"
            }
            $initResp = $initLine | ConvertFrom-Json
            if (-not $initResp.result -or -not $initResp.result.protocolVersion -or -not $initResp.result.serverInfo) {
                throw "Invalid MCP initialize response: $initLine"
            }
            $mcpProc.StandardInput.WriteLine($listReq)
            $mcpProc.StandardInput.Flush()
            $listLine = $mcpProc.StandardOutput.ReadLine()
            $mcpProc.StandardInput.Close()
            if ([string]::IsNullOrWhiteSpace($listLine)) {
                throw 'MCP server returned empty response for tools/list'
            }
            $listResp = $listLine | ConvertFrom-Json
            if (-not $listResp.result -or -not $listResp.result.tools -or $listResp.result.tools.Count -lt 20) {
                $cnt = if ($listResp.result -and $listResp.result.tools) { $listResp.result.tools.Count } else { 0 }
                throw "MCP tools/list returned insufficient tools count: $cnt"
            }
            Write-Host "    MCP OK: protocol=$($initResp.result.protocolVersion), tools=$($listResp.result.tools.Count)"
            if (-not $mcpProc.WaitForExit(5000)) {
                $mcpProc.Kill()
            }
        } finally {
            if ($mcpProc -and -not $mcpProc.HasExited) {
                try { $mcpProc.Kill() } catch {}
            }
            if ($mcpProc) { $mcpProc.Dispose() }
        }

        # Check 6: Portable AiEngineer.exe --local-pilot --smoke-test (GUI bundle)
        if ($IncludeGui) {
            Write-Host '==> [Smoke 6/6] Running portable AiEngineer.exe --local-pilot --smoke-test...'
            $gui = Join-Path $binOut 'AiEngineer.exe'
            $guiOut = Join-Path $smokeTemp 'gui.out'
            $guiErr = Join-Path $smokeTemp 'gui.err'
            $guiProc = Start-Process -FilePath $gui -ArgumentList @('--local-pilot', '--smoke-test') `
                -WorkingDirectory $binOut -RedirectStandardOutput $guiOut -RedirectStandardError $guiErr -Wait -PassThru -NoNewWindow
            if ($guiProc.ExitCode -ne 0) {
                $gOutTxt = if (Test-Path -LiteralPath $guiOut) { Get-Content -LiteralPath $guiOut -Raw -Encoding UTF8 } else { '' }
                $gErrTxt = if (Test-Path -LiteralPath $guiErr) { Get-Content -LiteralPath $guiErr -Raw -Encoding UTF8 } else { '' }
                Write-Host "    [Smoke 6/6] AiEngineer STDOUT:`n$gOutTxt"
                Write-Host "    [Smoke 6/6] AiEngineer STDERR:`n$gErrTxt"
                throw "Portable AiEngineer.exe --local-pilot --smoke-test failed with exit code $($guiProc.ExitCode)"
            }
        } else {
            Write-Host '==> [Smoke 6/6] Skipped GUI smoke check (-HeadlessOnly).'
        }
    } finally {
        $env:PATH = $savedPath
        if ($null -ne $savedPluginPath) { $env:QT_PLUGIN_PATH = $savedPluginPath } else { Remove-Item Env:QT_PLUGIN_PATH -ErrorAction SilentlyContinue }
        if ($null -ne $savedQpa) { $env:QT_QPA_PLATFORM = $savedQpa } else { Remove-Item Env:QT_QPA_PLATFORM -ErrorAction SilentlyContinue }
        if ($null -ne $savedCore) { $env:AICORE_DWG_CORE = $savedCore } else { Remove-Item Env:AICORE_DWG_CORE -ErrorAction SilentlyContinue }
        if ($null -ne $savedLegacyCore) { $env:VPROJECT_AI_DWG_CORE = $savedLegacyCore } else { Remove-Item Env:VPROJECT_AI_DWG_CORE -ErrorAction SilentlyContinue }
        if (Test-Path -LiteralPath $smokeTemp) {
            Remove-Item -LiteralPath $smokeTemp -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

# 7. Optional ZIP packaging
if ($ZipPath) {
    $zipParent = Split-Path -Parent $ZipPath
    if ($zipParent -and !(Test-Path -LiteralPath $zipParent)) {
        New-Item -Path $zipParent -ItemType Directory -Force | Out-Null
    }
    if (Test-Path -LiteralPath $ZipPath) {
        Remove-Item -LiteralPath $ZipPath -Force
    }
    Compress-Archive -Path (Join-Path $OutDir '*') -DestinationPath $ZipPath -Force
    Write-Output "Created portable archive: $ZipPath"
}

Write-Output "Release bundle packaged cleanly at: $OutDir (files: $($entries.Count), IncludeGui: $IncludeGui, DwgTfm: $resolvedDwgTfm, SmokeTestBundle: $SmokeTestBundle)"
