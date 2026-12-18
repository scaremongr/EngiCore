param(
    [string]$Version = '1.0.0-pilot.1',
    [string]$OutDir = '',
    [string]$QtRoot = 'C:\Qt\6.10.1\msvc2022_64',
    [string]$BuildDir = 'build_cmake',
    [bool]$IncludeGui = $true,
    [switch]$SmokeTestBundle
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if (-not $OutDir) {
    $OutDir = Join-Path $root ("artifacts\release\AiCore-$Version")
} elseif (-not [System.IO.Path]::IsPathRooted($OutDir)) {
    $OutDir = Join-Path $root $OutDir
}

$binSrc = Join-Path (Join-Path $root $BuildDir) 'bin\Release'
$dwgCandidates = @(
    (Join-Path $root 'dwg_core\bin\Release\net8.0'),
    (Join-Path $root 'dwg_core\bin\Release\net48'),
    (Join-Path $root 'dwg_core\bin\Release')
)
$dwgSrc = $dwgCandidates | Where-Object { Test-Path -LiteralPath (Join-Path $_ 'AiDwgCore.exe') } | Select-Object -First 1

if (!(Test-Path -LiteralPath (Join-Path $binSrc 'AiCoreCheck.exe'))) {
    throw "AiCoreCheck.exe not found in $binSrc. Run tools\verify.ps1 first."
}
if (-not $dwgSrc) {
    throw "AiDwgCore.exe not found in dwg_core\bin\Release\{net8.0,net48}. Run tools\verify.ps1 first."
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

# 3. Deploy Qt runtime dependencies via windeployqt (+ fallback direct copies + qoffscreen.dll for headless CI)
$windeployqt = Join-Path $QtRoot 'bin\windeployqt.exe'
$qtBin = Join-Path $QtRoot 'bin'
$prevPath = $env:PATH
try {
    $env:PATH = "$qtBin;$env:PATH"
    if (Test-Path -LiteralPath $windeployqt) {
        $deployTargets = @((Join-Path $binOut 'AiCoreCheck.exe'), (Join-Path $binOut 'AiCore.dll'))
        if ($IncludeGui) {
            $deployTargets += @((Join-Path $binOut 'AiEngineer.exe'), (Join-Path $binOut 'AiCoreUi.dll'))
        }
        foreach ($dt in $deployTargets) {
            & $windeployqt --release --no-translations --no-opengl-sw --no-system-d3d-compiler --dir $binOut $dt | Out-Null
            if ($LASTEXITCODE -ne 0) {
                throw "windeployqt failed for $dt with exit code $LASTEXITCODE"
            }
        }
    }
} finally {
    $env:PATH = $prevPath
}

$requiredQtDlls = @('Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Network.dll', 'Qt6Pdf.dll', 'Qt6Sql.dll', 'Qt6Xml.dll')
if ($IncludeGui) { $requiredQtDlls += 'Qt6Widgets.dll' }
foreach ($qd in $requiredQtDlls) {
    $srcDll = Join-Path $qtBin $qd
    $dstDll = Join-Path $binOut $qd
    if ((Test-Path -LiteralPath $srcDll) -and !(Test-Path -LiteralPath $dstDll)) {
        Copy-Item -LiteralPath $srcDll -Destination $dstDll -Force
    }
}

$platformsOut = Join-Path $binOut 'platforms'
New-Item -Path $platformsOut -ItemType Directory -Force | Out-Null
foreach ($plat in @('qwindows.dll', 'qoffscreen.dll')) {
    $pSrc = Join-Path (Join-Path $QtRoot 'plugins\platforms') $plat
    $pDst = Join-Path $platformsOut $plat
    if (Test-Path -LiteralPath $pSrc) {
        Copy-Item -LiteralPath $pSrc -Destination $pDst -Force
    }
}

# 4. Copy release docs & generate VERSION.txt + manifest_sha256.json
$docList = @(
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

$gitRev = ''
try { $gitRev = (& git -C $root rev-parse --short HEAD 2>$null | Out-String).Trim() } catch {}
$verContent = @(
    "version=$Version",
    "git_commit=$gitRev",
    "build_dir=$BuildDir",
    "include_gui=$IncludeGui",
    "built_at_utc=$([DateTime]::UtcNow.ToString('o'))"
) -join "`r`n"
[System.IO.File]::WriteAllText((Join-Path $OutDir 'VERSION.txt'), $verContent, (New-Object System.Text.UTF8Encoding($false)))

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
    files_count = $entries.Count
    files = @($entries.ToArray())
}
$manifestJson = ConvertTo-Json -InputObject $manifestObj -Depth 5
[System.IO.File]::WriteAllText((Join-Path $OutDir 'manifest_sha256.json'), $manifestJson, (New-Object System.Text.UTF8Encoding($false)))

# 5. Isolated portable smoke test (strip Qt from PATH and clear env overrides!)
if ($SmokeTestBundle) {
    $savedPath = $env:PATH
    $savedPluginPath = $env:QT_PLUGIN_PATH
    $savedQpa = $env:QT_QPA_PLATFORM
    $savedCore = $env:AICORE_DWG_CORE
    $smokeTemp = Join-Path ([System.IO.Path]::GetTempPath()) ("AiCoreBundleSmoke_" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -Path $smokeTemp -ItemType Directory -Force | Out-Null

    try {
        # Strip any Qt segments from PATH so only DLLs inside $binOut can resolve
        $qtNorm = [System.IO.Path]::GetFullPath($QtRoot).TrimEnd('\').ToLowerInvariant()
        $cleanPathParts = ($savedPath -split ';') | Where-Object {
            $_.Trim() -ne '' -and (-not $_.ToLowerInvariant().Contains($qtNorm))
        }
        $env:PATH = ($cleanPathParts -join ';')
        Remove-Item Env:QT_PLUGIN_PATH -ErrorAction SilentlyContinue
        Remove-Item Env:AICORE_DWG_CORE -ErrorAction SilentlyContinue
        $env:QT_QPA_PLATFORM = 'offscreen'

        $manifestData = Get-Content -LiteralPath (Join-Path $OutDir 'manifest_sha256.json') -Raw -Encoding UTF8 | ConvertFrom-Json
        if ([int]$manifestData.files_count -ne $manifestData.files.Count) {
            throw "Manifest files_count ($($manifestData.files_count)) != actual files array length ($($manifestData.files.Count))"
        }
        foreach ($requiredRel in @('bin/AiCoreCheck.exe', 'bin/AiDwgCore/AiDwgCore.exe', 'docs/THIRD_PARTY_LICENSES.md', 'VERSION.txt')) {
            $mEntry = $manifestData.files | Where-Object { $_.path -eq $requiredRel } | Select-Object -First 1
            if ($null -eq $mEntry) {
                throw "Missing required payload entry in manifest_sha256.json: $requiredRel"
            }
            $diskPath = Join-Path $OutDir ($requiredRel.Replace('/', '\'))
            if (!(Test-Path -LiteralPath $diskPath)) {
                throw "Manifest entry missing on disk: $diskPath"
            }
            $actualHash = (Get-FileHash -LiteralPath $diskPath -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($actualHash -ne $mEntry.sha256) {
                throw "SHA-256 mismatch for ${requiredRel}: expected $($mEntry.sha256), got $actualHash"
            }
        }

        $cli = Join-Path $binOut 'AiCoreCheck.exe'
        $verProc = Start-Process -FilePath $cli -ArgumentList @('--version') -Wait -PassThru -NoNewWindow
        if ($verProc.ExitCode -ne 0) {
            throw "Portable AiCoreCheck.exe --version failed with exit code $($verProc.ExitCode)"
        }

        # Run a real bundle manifest check with invalid/missing file -> must produce register.json + exit code 20 without Qt on PATH!
        $smokeManifest = Join-Path $smokeTemp 'smoke_manifest.json'
        $smokeOut = Join-Path $smokeTemp 'out'
        $mObj = [PSCustomObject]@{
            schema_version = 1
            current = @((Join-Path $smokeTemp 'missing_spec.xlsx'))
        }
        $mJson = ConvertTo-Json -InputObject $mObj -Depth 4
        [System.IO.File]::WriteAllText($smokeManifest, $mJson, (New-Object System.Text.UTF8Encoding($false)))

        $chkProc = Start-Process -FilePath $cli -ArgumentList @('--input', $smokeManifest, '--out', $smokeOut) -Wait -PassThru -NoNewWindow
        if ($chkProc.ExitCode -ne 20) {
            throw "Portable AiCoreCheck.exe incomplete smoke check returned $($chkProc.ExitCode), expected 20"
        }
        if (!(Test-Path -LiteralPath (Join-Path $smokeOut 'register.json'))) {
            throw "Portable AiCoreCheck.exe did not write register.json"
        }

        # Verify bundled AiDwgCore.exe works cleanly from bin\AiDwgCore\
        $bundledDwg = Join-Path $dwgOut 'AiDwgCore.exe'
        $dwgSelfOut = Join-Path $smokeTemp 'dwg_bundle.json'
        $dwgOutDir = Join-Path $smokeTemp 'dwg_selftest_out'
        New-Item -Path $dwgOutDir -ItemType Directory -Force | Out-Null
        $dwgProc = Start-Process -FilePath $bundledDwg -ArgumentList @('--self-test', '--out-dir', $dwgOutDir) -RedirectStandardOutput $dwgSelfOut -Wait -PassThru -NoNewWindow
        if ($dwgProc.ExitCode -ne 0 -or !(Test-Path -LiteralPath $dwgSelfOut)) {
            throw "Bundled AiDwgCore.exe --self-test failed with exit code $($dwgProc.ExitCode)"
        }
        $dwgJson = Get-Content -LiteralPath $dwgSelfOut -Raw -Encoding UTF8 | ConvertFrom-Json
        if (-not $dwgJson.ok -or -not $dwgJson.result.all_passed) {
            throw "Bundled AiDwgCore.exe --self-test JSON did not report ok/all_passed"
        }

        if ($IncludeGui) {
            $gui = Join-Path $binOut 'AiEngineer.exe'
            $guiProc = Start-Process -FilePath $gui -ArgumentList @('--local-pilot', '--smoke-test') -Wait -PassThru -NoNewWindow
            if ($guiProc.ExitCode -ne 0) {
                throw "Portable AiEngineer.exe --local-pilot --smoke-test failed with exit code $($guiProc.ExitCode)"
            }
        }
    } finally {
        $env:PATH = $savedPath
        if ($null -ne $savedPluginPath) { $env:QT_PLUGIN_PATH = $savedPluginPath } else { Remove-Item Env:QT_PLUGIN_PATH -ErrorAction SilentlyContinue }
        if ($null -ne $savedQpa) { $env:QT_QPA_PLATFORM = $savedQpa } else { Remove-Item Env:QT_QPA_PLATFORM -ErrorAction SilentlyContinue }
        if ($null -ne $savedCore) { $env:AICORE_DWG_CORE = $savedCore } else { Remove-Item Env:AICORE_DWG_CORE -ErrorAction SilentlyContinue }
        if (Test-Path -LiteralPath $smokeTemp) {
            Remove-Item -LiteralPath $smokeTemp -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

Write-Output "Release bundle packaged cleanly at: $OutDir (files: $($entries.Count), SmokeTestBundle: $SmokeTestBundle)"
