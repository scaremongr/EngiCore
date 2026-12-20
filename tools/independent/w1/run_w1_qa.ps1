<#
.SYNOPSIS
    Single-command independent W1 QA runner for AiCore.
    Verifies any explicitly specified local AiCore build in a unique temp directory
    without modifying the target repository and without falling back to stale binaries in PATH.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$TargetRoot,

    [string]$BuildDir = '',
    [string]$DwgCoreExe = '',
    [string]$AcadSharpDll = '',
    [string]$QtRoot = 'C:\Qt\6.10.1\msvc2022_64',
    [string]$DotnetExe = '',
    [string]$PythonExe = 'python',
    [string]$PythonDeps = '',
    [string]$OutputDir = '',
    [ValidateSet('All', 'Baseline', 'Extended', 'Plot', 'Delivery', 'NegativeControl')]
    [string]$Mode = 'All',
    [switch]$SelfTestFail
)

$ErrorActionPreference = 'Stop'

function Resolve-FullPath([string]$p) {
    if ([string]::IsNullOrWhiteSpace($p)) { return '' }
    return (Resolve-Path -LiteralPath $p).Path
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$qaRepoRoot = Resolve-FullPath (Join-Path $scriptDir '..\..\..')
$probeSrcDir = Join-Path $qaRepoRoot 'tests\independent\w1\probe'
$shapeSrcDir = Join-Path $qaRepoRoot 'tests\independent\w1\shape'
$suitePy = Join-Path $qaRepoRoot 'tests\independent\w1\qa_suite.py'

if (-not (Test-Path -LiteralPath $TargetRoot)) {
    throw "INFRA_MISSING: TargetRoot does not exist: $TargetRoot"
}
$targetRootFull = Resolve-FullPath $TargetRoot

function Get-GitState([string]$repoPath) {
    $sha = 'unknown'
    $dirty = 'unknown'
    $porcelain = ''
    try {
        $shaOut = (& git -C $repoPath rev-parse HEAD 2>$null)
        if ($LASTEXITCODE -eq 0 -and $shaOut) { $sha = ($shaOut | Select-Object -First 1).Trim() }
        $stOut = (& git --no-optional-locks -C $repoPath status --porcelain 2>$null)
        if ($LASTEXITCODE -eq 0) {
            $porcelain = ($stOut -join "`n")
            $dirty = if ($stOut) { 'dirty' } else { 'clean' }
        }
    } catch {
        $sha = 'non-git'
    }
    return [pscustomobject]@{ Sha = $sha; Dirty = $dirty; Porcelain = $porcelain }
}

$qaState = Get-GitState $qaRepoRoot
$targetStateBefore = Get-GitState $targetRootFull
$targetSha = $targetStateBefore.Sha
$targetDirty = $targetStateBefore.Dirty

# Unique temp output dir
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
    $rand = [Guid]::NewGuid().ToString('N').Substring(0, 6)
    $OutputDir = Join-Path ([System.IO.Path]::GetTempPath()) "AiCoreW1QA_${stamp}_${rand}"
}
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
$outFull = Resolve-FullPath $OutputDir

$resultsJson = Join-Path $outFull 'results.json'
$resultsMd = Join-Path $outFull 'summary.md'

$pythonFull = ''
if (Test-Path -LiteralPath $PythonExe) {
    $pythonFull = Resolve-FullPath $PythonExe
} else {
    $pyCmd = Get-Command $PythonExe -ErrorAction SilentlyContinue
    if ($pyCmd) { $pythonFull = $pyCmd.Source }
    else { throw "INFRA_MISSING: Python executable not found: $PythonExe" }
}

if ($Mode -eq 'NegativeControl') {
    $pyArgs = @(
        $suitePy,
        '--probe-exe', (Join-Path $outFull 'unused_probe.exe'),
        '--shape-exe', (Join-Path $outFull 'unused_shape.exe'),
        '--work-dir', (Join-Path $outFull 'work'),
        '--output-json', $resultsJson,
        '--output-md', $resultsMd,
        '--mode', $Mode,
        '--target-root', $targetRootFull,
        '--target-sha', $targetSha,
        '--target-dirty', $targetDirty,
        '--qa-sha', $qaState.Sha,
        '--qa-dirty', $qaState.Dirty,
        '--target-status-unchanged', 'True'
    )
    if ($SelfTestFail) { $pyArgs += '--selftest-fail' }
    & $pythonFull @pyArgs
    exit $LASTEXITCODE
}

# Resolve explicit BuildDir strictly within TargetRoot unless overridden
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $candCmake = Join-Path $targetRootFull 'build_cmake'
    $candHeadless = Join-Path $targetRootFull 'build_headless'
    if (Test-Path -LiteralPath (Join-Path $candCmake 'lib\Release\AiCore.lib')) {
        $BuildDir = $candCmake
    } elseif (Test-Path -LiteralPath (Join-Path $candHeadless 'lib\Release\AiCore.lib')) {
        $BuildDir = $candHeadless
    } else {
        throw "INFRA_MISSING: AiCore.lib not found under $targetRootFull\build_cmake or build_headless. Pass -BuildDir explicitly."
    }
}
$buildDirFull = Resolve-FullPath $BuildDir
$aiCoreLib = Join-Path $buildDirFull 'lib\Release\AiCore.lib'
$aiCoreDllDir = Join-Path $buildDirFull 'bin\Release'
$aiCoreDll = Join-Path $aiCoreDllDir 'AiCore.dll'

if (-not (Test-Path -LiteralPath $aiCoreLib)) { throw "INFRA_MISSING: AiCore.lib missing: $aiCoreLib" }
if (-not (Test-Path -LiteralPath $aiCoreDll)) { throw "INFRA_MISSING: AiCore.dll missing: $aiCoreDll" }

# Resolve DwgCoreExe strictly under TargetRoot unless explicitly overridden
if ([string]::IsNullOrWhiteSpace($DwgCoreExe)) {
    $c1 = Join-Path $targetRootFull 'dwg_core\bin\Release\net8.0\AiDwgCore.exe'
    $c2 = Join-Path $targetRootFull 'dwg_core\bin\Release\net48\AiDwgCore.exe'
    $c3 = Join-Path $targetRootFull 'dwg_core\bin\Release\AiDwgCore.exe'
    if (Test-Path -LiteralPath $c1) { $DwgCoreExe = $c1 }
    elseif (Test-Path -LiteralPath $c2) { $DwgCoreExe = $c2 }
    elseif (Test-Path -LiteralPath $c3) { $DwgCoreExe = $c3 }
    else { throw "INFRA_MISSING: AiDwgCore.exe not found under $targetRootFull\dwg_core\bin\Release. Pass -DwgCoreExe explicitly." }
}
$dwgCoreFull = Resolve-FullPath $DwgCoreExe

if ([string]::IsNullOrWhiteSpace($AcadSharpDll)) {
    $dwgDir = Split-Path -Parent $dwgCoreFull
    $candDll = Join-Path $dwgDir 'ACadSharp.dll'
    if (Test-Path -LiteralPath $candDll) {
        $AcadSharpDll = $candDll
    } else {
        $candDll2 = Join-Path $targetRootFull 'dwg_core\bin\Release\net8.0\ACadSharp.dll'
        if (Test-Path -LiteralPath $candDll2) { $AcadSharpDll = $candDll2 }
        else { throw "INFRA_MISSING: ACadSharp.dll not found next to $dwgCoreFull. Pass -AcadSharpDll explicitly." }
    }
}
$acadSharpFull = Resolve-FullPath $AcadSharpDll

if (-not (Test-Path -LiteralPath (Join-Path $QtRoot 'bin'))) {
    throw "INFRA_MISSING: QtRoot\bin not found: $QtRoot\bin"
}
$qtRootFull = Resolve-FullPath $QtRoot

if ([string]::IsNullOrWhiteSpace($DotnetExe)) {
    $userDotnet = Join-Path $env:LOCALAPPDATA 'Microsoft\dotnet\dotnet.exe'
    if (Test-Path -LiteralPath $userDotnet) {
        $DotnetExe = $userDotnet
    } else {
        $DotnetExe = 'dotnet'
    }
}

Write-Host "=== AiCore W1/W2 Independent QA ==="
Write-Host "QARepo       : $qaRepoRoot ($($qaState.Sha) / $($qaState.Dirty))"
Write-Host "TargetRoot   : $targetRootFull"
Write-Host "TargetSHA    : $targetSha ($targetDirty)"
Write-Host "BuildDir     : $buildDirFull"
Write-Host "AiCore.dll   : $aiCoreDll (SHA256=$((Get-FileHash -Algorithm SHA256 -LiteralPath $aiCoreDll).Hash.Substring(0,16)))"
Write-Host "AiDwgCore    : $dwgCoreFull (SHA256=$((Get-FileHash -Algorithm SHA256 -LiteralPath $dwgCoreFull).Hash.Substring(0,16)))"
Write-Host "ACadSharp    : $acadSharpFull"
Write-Host "OutputDir    : $outFull"
Write-Host "Mode         : $Mode"

# Build isolated probe & shape into OutputDir (never into TargetRoot or QA repo!)
$probeBuildDir = Join-Path $outFull 'probe_build'
$shapeOutDir = Join-Path $outFull 'shape_bin'

Write-Host "--- Configuring & building w1_probe ---"
& cmake -S $probeSrcDir -B $probeBuildDir -G 'Visual Studio 17 2022' -A x64 `
    "-DTARGET_ROOT=$($targetRootFull.Replace('\','/'))" `
    "-DTARGET_BUILD_DIR=$($buildDirFull.Replace('\','/'))" `
    "-DCMAKE_PREFIX_PATH=$($qtRootFull.Replace('\','/'))"
if ($LASTEXITCODE -ne 0) { throw "Failed to configure w1_probe (exit $LASTEXITCODE)" }

& cmake --build $probeBuildDir --config Release --parallel 2
if ($LASTEXITCODE -ne 0) { throw "Failed to build w1_probe (exit $LASTEXITCODE)" }

$probeExe = Join-Path $probeBuildDir 'Release\w1_probe.exe'
if (-not (Test-Path -LiteralPath $probeExe)) {
    throw "INFRA_MISSING: w1_probe.exe not produced at $probeExe"
}

Write-Host "--- Building shape reader/writer (isolated obj/bin in OutputDir) ---"
$shapeCopyDir = Join-Path $outFull 'shape_src'
$shapeObjDir = Join-Path $outFull 'shape_obj'
New-Item -ItemType Directory -Force -Path $shapeCopyDir, $shapeObjDir, $shapeOutDir | Out-Null
Copy-Item -LiteralPath (Join-Path $shapeSrcDir 'shape.csproj') -Destination (Join-Path $shapeCopyDir 'shape.csproj') -Force
Copy-Item -LiteralPath (Join-Path $shapeSrcDir 'Program.cs') -Destination (Join-Path $shapeCopyDir 'Program.cs') -Force

& $DotnetExe build (Join-Path $shapeCopyDir 'shape.csproj') -c Release -o $shapeOutDir `
    "-p:AcadSharpDll=$acadSharpFull" `
    "-p:BaseIntermediateOutputPath=$shapeObjDir\" `
    "-p:MSBuildProjectExtensionsPath=$shapeObjDir\" `
    --nologo
if ($LASTEXITCODE -ne 0) { throw "Failed to build shape.csproj (exit $LASTEXITCODE)" }

$shapeExe = Join-Path $shapeOutDir 'shape.exe'
if (-not (Test-Path -LiteralPath $shapeExe)) {
    throw "INFRA_MISSING: shape.exe not produced at $shapeExe"
}

# Build strict isolated environment: NO fallback to old AiCore builds in PATH!
$prevPath = $env:PATH
$prevDwg = $env:AICORE_DWG_CORE
$prevContracts = $env:AICORE_CONTRACTS_DIR
$prevQtQpa = $env:QT_QPA_PLATFORM
$prevPyPath = $env:PYTHONPATH

try {
    $sysRoot = $env:SystemRoot
    $env:PATH = "$aiCoreDllDir;$qtRootFull\bin;$sysRoot\System32;$sysRoot"
    $env:AICORE_DWG_CORE = $dwgCoreFull
    $contractsDir = Join-Path $targetRootFull 'contracts'
    if (Test-Path -LiteralPath $contractsDir) {
        $env:AICORE_CONTRACTS_DIR = $contractsDir
    } else {
        Remove-Item Env:AICORE_CONTRACTS_DIR -ErrorAction SilentlyContinue
    }
    $env:QT_QPA_PLATFORM = 'offscreen'
    if (-not [string]::IsNullOrWhiteSpace($PythonDeps)) {
        $env:PYTHONPATH = (Resolve-FullPath $PythonDeps)
    } else {
        Remove-Item Env:PYTHONPATH -ErrorAction SilentlyContinue
    }

    $pyArgs = @(
        $suitePy,
        '--probe-exe', $probeExe,
        '--shape-exe', $shapeExe,
        '--work-dir', (Join-Path $outFull 'work'),
        '--output-json', $resultsJson,
        '--output-md', $resultsMd,
        '--mode', $Mode,
        '--target-root', $targetRootFull,
        '--target-sha', $targetSha,
        '--target-dirty', $targetDirty,
        '--qa-sha', $qaState.Sha,
        '--qa-dirty', $qaState.Dirty,
        '--dwg-core-exe', $dwgCoreFull
    )
    if ($SelfTestFail) { $pyArgs += '--selftest-fail' }

    & $pythonFull @pyArgs
    $suiteExit = $LASTEXITCODE
}
finally {
    $env:PATH = $prevPath
    if ($null -ne $prevDwg) { $env:AICORE_DWG_CORE = $prevDwg } else { Remove-Item Env:AICORE_DWG_CORE -ErrorAction SilentlyContinue }
    if ($null -ne $prevContracts) { $env:AICORE_CONTRACTS_DIR = $prevContracts } else { Remove-Item Env:AICORE_CONTRACTS_DIR -ErrorAction SilentlyContinue }
    if ($null -ne $prevQtQpa) { $env:QT_QPA_PLATFORM = $prevQtQpa } else { Remove-Item Env:QT_QPA_PLATFORM -ErrorAction SilentlyContinue }
    if ($null -ne $prevPyPath) { $env:PYTHONPATH = $prevPyPath } else { Remove-Item Env:PYTHONPATH -ErrorAction SilentlyContinue }
}

$targetStateAfter = Get-GitState $targetRootFull
$targetStatusUnchanged = ($targetStateBefore.Porcelain -eq $targetStateAfter.Porcelain)
$qaStateAfter = Get-GitState $qaRepoRoot
$qaStatusUnchanged = ($qaState.Porcelain -eq $qaStateAfter.Porcelain)
Write-Host "TargetStatusUnchanged : $targetStatusUnchanged"
Write-Host "QARepoStatusUnchanged : $qaStatusUnchanged"

if (Test-Path -LiteralPath $resultsJson) {
    $rj = Get-Content -LiteralPath $resultsJson -Raw -Encoding UTF8 | ConvertFrom-Json
    $rj.meta.target_status_unchanged = [string]$targetStatusUnchanged
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($resultsJson, ($rj | ConvertTo-Json -Depth 16), $utf8NoBom)
}

if (-not $targetStatusUnchanged) {
    Write-Host "ERROR: TargetRoot git status changed during QA run!"
    $suiteExit = 1
}
if (-not $qaStatusUnchanged) {
    Write-Host "ERROR: QARepo git status changed during QA run!"
    $suiteExit = 1
}

exit $suiteExit
