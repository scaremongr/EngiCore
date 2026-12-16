# Windows PowerShell 5.1+ / VS 2022 x64. Runs entirely from this checkout.
[CmdletBinding()]
param(
    [ValidateSet('All', 'Desktop', 'Headless', 'Cad')]
    [string]$Mode = 'All',
    [string]$QtRoot = 'C:\Qt\6.10.1\msvc2022_64',
    [string]$PackageSource,
    [string]$MSBuildPath
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$logs = Join-Path $root 'artifacts\verify'
$oldEnv = @{}
foreach ($key in 'PATH','QT_PLUGIN_PATH','QT_QPA_PLATFORM','AICORE_DWG_CORE','AICORE_VERIFY_DWG_DIR','AICORE_REQUIRE_DWG_FIXTURES','AICORE_TEST_FIXTURES_DIR') {
    $oldEnv[$key] = [Environment]::GetEnvironmentVariable($key)
}

function Invoke-AiCoreCheck {
    param([string]$Program, [string[]]$Arguments)
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE" }
}

function Test-AiCoreConfiguration {
    param([string]$BuildDir, [string]$Ui)
    $build = Join-Path $root $BuildDir
    Invoke-AiCoreCheck 'cmake' @(
        '-S', $root, '-B', $build, '-G', 'Visual Studio 17 2022', '-A', 'x64',
        "-DCMAKE_PREFIX_PATH=$QtRoot", "-DAICORE_BUILD_UI=$Ui", "-DAICORE_BUILD_APP=$Ui",
        '-DAICORE_BUILD_TESTS=ON', '-DAICORE_BUILD_SHARED=ON'
    )
    Invoke-AiCoreCheck 'cmake' @('--build', $build, '--config', 'Release', '--parallel', '3')
    Invoke-AiCoreCheck 'ctest' @('--test-dir', $build, '-C', 'Release', '--no-tests=error', '--output-on-failure')
    # ctest aggregates QTest cases. Request per-case logs and catch missing DWG or skipped coverage.
    $log = Join-Path $logs "$BuildDir.txt"
    $program = Join-Path $build 'bin\Release\AiCoreTests.exe'
    try { Invoke-AiCoreCheck $program @('-o', "$log,txt") }
    finally {
        if (Test-Path -LiteralPath $log) { Get-Content -LiteralPath $log -Encoding UTF8 }
    }
    if (!(Select-String -LiteralPath $log -Pattern '^PASS\s+:\s+.*::testDwgCoreStandaloneRoundtrip\(' -Quiet)) {
        throw "DWG test missing or skipped in $BuildDir"
    }
    if (Select-String -LiteralPath $log -Pattern '^SKIP\s+:' -Quiet) {
        throw "Skipped QTest cases in $BuildDir"
    }

    $contractLog = Join-Path $logs "${BuildDir}_contracts.txt"
    $contractProgram = Join-Path $build 'bin\Release\AiCoreContractTests.exe'
    try { Invoke-AiCoreCheck $contractProgram @('-o', "$contractLog,txt") }
    finally {
        if (Test-Path -LiteralPath $contractLog) { Get-Content -LiteralPath $contractLog -Encoding UTF8 }
    }
    if (Select-String -LiteralPath $contractLog -Pattern '^SKIP\s+:' -Quiet) {
        throw "Skipped QTest cases in $BuildDir (AiCoreContractTests)"
    }
}

Push-Location -LiteralPath $root
try {
    New-Item -Path $logs -ItemType Directory -Force | Out-Null
    if (!$MSBuildPath) {
        $finder = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
        if (!(Test-Path -LiteralPath $finder)) { throw 'VS 2022 not found. Specify -MSBuildPath.' }
        $MSBuildPath = & $finder -latest -version '[17.0,18.0)' -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\Current\Bin\MSBuild.exe' | Select-Object -First 1
    }
    if (!$MSBuildPath -or !(Test-Path -LiteralPath $MSBuildPath)) { throw 'MSBuild.exe not found.' }
    $options = @('dwg_core\AiDwgCore.csproj', '/restore', '/t:Build', '/p:Configuration=Release',
                 '/p:Platform=x64', '/p:AiDwgCoreDeployDir=', '/verbosity:minimal')
    if ($PackageSource) { $options += "/p:RestoreSources=$PackageSource" }
    Invoke-AiCoreCheck $MSBuildPath $options
    $env:AICORE_DWG_CORE = Join-Path $root 'dwg_core\bin\Release\AiDwgCore.exe'
    $cadLog = Join-Path $logs 'dwg.json'
    $samples = Join-Path $logs 'dwg'
    $env:AICORE_VERIFY_DWG_DIR = $samples
    $env:AICORE_REQUIRE_DWG_FIXTURES = '1'
    $env:AICORE_TEST_FIXTURES_DIR = Join-Path $root 'tests\fixtures'
    & $env:AICORE_DWG_CORE --self-test --out-dir $samples | Set-Content -LiteralPath $cadLog -Encoding UTF8
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath $cadLog -Encoding UTF8
        throw 'CAD self-test failed'
    }
    $report = Get-Content -LiteralPath $cadLog -Raw -Encoding UTF8 | ConvertFrom-Json
    if (!$report.ok -or !$report.result.all_passed -or $report.result.tests_passed_count -lt 1) {
        throw "Invalid CAD self-test result. See $cadLog"
    }
    Write-Host "CAD groups passed: $($report.result.tests_passed_count)"
    if ($Mode -ne 'Cad') {
        $QtRoot = (Resolve-Path -LiteralPath $QtRoot).Path
        if (!(Test-Path -LiteralPath "$QtRoot\bin\Qt6Pdf.dll")) { throw "Qt6 Pdf missing from $QtRoot" }
        $env:PATH = "$QtRoot\bin;$env:PATH"
        $env:QT_PLUGIN_PATH = Join-Path $QtRoot 'plugins'
        $env:QT_QPA_PLATFORM = 'offscreen'
        if ($Mode -in 'Desktop','All') { Test-AiCoreConfiguration 'build_cmake' 'ON' }
        if ($Mode -in 'Headless','All') { Test-AiCoreConfiguration 'build_headless' 'OFF' }
    }
    Write-Host "AiCore $Mode checks passed. Logs: $logs"
} finally {
    foreach ($key in $oldEnv.Keys) { [Environment]::SetEnvironmentVariable($key, $oldEnv[$key], 'Process') }
    Pop-Location
}
