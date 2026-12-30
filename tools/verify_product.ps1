# W7-0-03: Unified Product Verification Runner
# Separates PASS / FAIL / NOT RUN / BLOCKED across mandatory and optional levels.
# Missing or failed mandatory level ALWAYS yields a non-zero exit code.

[CmdletBinding()]
param(
    [string[]]$Level = @('All'),
    [string[]]$Scenario = @('All'),
    [string]$BuildDir = '',
    [string]$OutDir = '',
    [string]$QtRoot = 'C:\Qt\6.10.1\msvc2022_64',
    [string]$DwgCore = '',
    [string]$VProjectDir = '',
    [switch]$GuiSmoke,
    [string[]]$RequireLevels = @('Contracts'),
    [int]$Seed = 20261228
)

$ErrorActionPreference = 'Stop'
$validLevels = @('All', 'Contracts', 'Db', 'Replay', 'Evidence', 'QTest', 'Gui')
$Level = @($Level | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$RequireLevels = @($RequireLevels | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$Scenario = @($Scenario | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
foreach ($lv in $Level) {
    if ($validLevels -notcontains $lv) { throw "Invalid -Level '$lv'. Allowed: $($validLevels -join ', ')" }
}
foreach ($rlv in $RequireLevels) {
    if ($validLevels -notcontains $rlv) { throw "Invalid -RequireLevels '$rlv'. Allowed: $($validLevels -join ', ')" }
}
$root = Split-Path -Parent $PSScriptRoot
$runId = 'qa-' + [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ') + '-' + ([guid]::NewGuid().ToString('N').Substring(0, 8))
if (-not $OutDir) {
    $OutDir = Join-Path $root ("artifacts\qa\runs\$runId")
}
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null

$startedUtc = [DateTime]::UtcNow.ToString('o')
$allLevels = @('Contracts', 'Db', 'Replay', 'Evidence', 'QTest', 'Gui')
$selectedLevels = if ($Level -contains 'All') { $allLevels } else { $Level }
if ($RequireLevels -contains 'All') { $RequireLevels = $allLevels }

$levelResults = [ordered]@{}
$checks = New-Object 'System.Collections.Generic.List[object]'
$missingSources = New-Object 'System.Collections.Generic.List[object]'

function Resolve-PythonExe {
    foreach ($cand in @('python3', 'python')) {
        $cmd = Get-Command $cand -ErrorAction SilentlyContinue
        if ($cmd) { return $cmd.Source }
    }
    throw 'Neither python3 nor python found in PATH'
}
$PythonExe = Resolve-PythonExe

$ResolvedDwgCore = $DwgCore
if (-not $ResolvedDwgCore) {
    foreach ($cand in @(
        (Join-Path $root 'dwg_core\bin\Release\net48\AiDwgCore.exe'),
        (Join-Path $root 'dwg_core\bin\Release\AiDwgCore.exe')
    )) {
        if (Test-Path -LiteralPath $cand) { $ResolvedDwgCore = $cand; break }
    }
}

function Invoke-LoggedPython {
    param([string]$ScriptPath, [string[]]$ArgsList, [string]$LogFile)
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $output = & $PythonExe $ScriptPath @ArgsList 2>&1
    $exitCode = $LASTEXITCODE
    $ErrorActionPreference = $prev
    $sw.Stop()
    ($output | Out-String) | Set-Content -LiteralPath $LogFile -Encoding UTF8
    return [pscustomobject]@{
        ExitCode = $exitCode
        DurationMs = [int]$sw.ElapsedMilliseconds
        Output = ($output | Out-String).Trim()
    }
}

foreach ($lvl in $allLevels) {
    $isSelected = ($selectedLevels -contains $lvl)
    $isMandatory = ($RequireLevels -contains $lvl)
    if (-not $isSelected) {
        $levelResults[$lvl] = [ordered]@{
            status = 'NOT RUN'
            mandatory = $isMandatory
            reason = 'Not selected in -Level'
            duration_ms = 0
        }
        continue
    }

    switch ($lvl) {
        'Contracts' {
            $script = Join-Path $root 'qa\contracts\validate_contracts.py'
            $log = Join-Path $OutDir 'contracts.log'
            if (-not (Test-Path -LiteralPath $script)) {
                $levelResults[$lvl] = [ordered]@{ status = 'BLOCKED'; mandatory = $isMandatory; reason = 'qa/contracts/validate_contracts.py missing'; duration_ms = 0 }
                $missingSources.Add([ordered]@{ source = 'qa/contracts/validate_contracts.py'; reason = 'File not found' })
            } else {
                $r = Invoke-LoggedPython -ScriptPath $script -ArgsList @('--self-test') -LogFile $log
                $st = if ($r.ExitCode -eq 0) { 'PASS' } else { 'FAIL' }
                $levelResults[$lvl] = [ordered]@{ status = $st; mandatory = $isMandatory; reason = $r.Output; duration_ms = $r.DurationMs }
                $checks.Add([ordered]@{
                    check_id = 'W7-0-02-contracts'
                    level = 'Contracts'
                    expected = 'All W7 JSON schemas, fingerprint vectors, and positive/negative samples validate'
                    observed = $r.Output
                    status = $st
                    duration_ms = $r.DurationMs
                    evidence_refs = @('contracts.log')
                    uncovered_levels = @()
                })
            }
        }
        'Db' {
            $script = Join-Path $root 'qa\db\test_pg_telemetry.py'
            $log = Join-Path $OutDir 'db_telemetry.log'
            if (-not (Test-Path -LiteralPath $script)) {
                $levelResults[$lvl] = [ordered]@{ status = 'NOT RUN'; mandatory = $isMandatory; reason = 'qa/db/test_pg_telemetry.py not yet integrated'; duration_ms = 0 }
                $missingSources.Add([ordered]@{ source = 'qa/db/test_pg_telemetry.py'; reason = 'Not present in checkout' })
            } else {
                $r = Invoke-LoggedPython -ScriptPath $script -ArgsList @('--out-dir', $OutDir) -LogFile $log
                $st = if ($r.ExitCode -eq 0) { 'PASS' } elseif ($r.ExitCode -eq 2) { 'BLOCKED' } else { 'FAIL' }
                $levelResults[$lvl] = [ordered]@{ status = $st; mandatory = $isMandatory; reason = $r.Output; duration_ms = $r.DurationMs }
                $checks.Add([ordered]@{
                    check_id = 'W7-5-pg-migrations-and-tel'
                    level = 'Db'
                    expected = 'Disposable PostgreSQL cluster passes Migration A/B idempotency and TEL-09/12/16/19'
                    observed = $r.Output
                    status = $st
                    duration_ms = $r.DurationMs
                    evidence_refs = @('db_telemetry.log')
                    uncovered_levels = @('VProject-Host-Cpp', 'VProject-Admin-UI')
                })
            }
        }
        'Replay' {
            $script = Join-Path $root 'qa\scenarios\run_replay_suite.py'
            $log = Join-Path $OutDir 'replay_suite.log'
            if (-not (Test-Path -LiteralPath $script)) {
                $levelResults[$lvl] = [ordered]@{ status = 'NOT RUN'; mandatory = $isMandatory; reason = 'qa/scenarios/run_replay_suite.py not yet integrated'; duration_ms = 0 }
                $missingSources.Add([ordered]@{ source = 'qa/scenarios/run_replay_suite.py'; reason = 'Not present in checkout' })
            } else {
                $scArg = ($Scenario -join ',')
                $r = Invoke-LoggedPython -ScriptPath $script -ArgsList @('--out-dir', $OutDir, '--seed', "$Seed", '--scenarios', $scArg) -LogFile $log
                $st = if ($r.ExitCode -eq 0) { 'PASS' } else { 'FAIL' }
                $levelResults[$lvl] = [ordered]@{ status = $st; mandatory = $isMandatory; reason = $r.Output; duration_ms = $r.DurationMs }
                $checks.Add([ordered]@{
                    check_id = 'W7-3-replay-suite'
                    level = 'Replay'
                    expected = 'Loopback HTTP replay, document oracles, and mutation sensitivity checks pass (PQA-01,04,05,08)'
                    observed = $r.Output
                    status = $st
                    duration_ms = $r.DurationMs
                    evidence_refs = @('replay_suite.log')
                    uncovered_levels = @('Live-LLM-Provider')
                })
            }
        }
        'Evidence' {
            $script = Join-Path $root 'qa\analysis\eval_qa_agent.py'
            $log = Join-Path $OutDir 'evidence_qa.log'
            if (-not (Test-Path -LiteralPath $script)) {
                $levelResults[$lvl] = [ordered]@{ status = 'NOT RUN'; mandatory = $isMandatory; reason = 'qa/analysis/eval_qa_agent.py not yet integrated'; duration_ms = 0 }
                $missingSources.Add([ordered]@{ source = 'qa/analysis/eval_qa_agent.py'; reason = 'Not present in checkout' })
            } else {
                $r = Invoke-LoggedPython -ScriptPath $script -ArgsList @('--out-dir', $OutDir) -LogFile $log
                $st = if ($r.ExitCode -eq 0) { 'PASS' } else { 'FAIL' }
                $levelResults[$lvl] = [ordered]@{ status = $st; mandatory = $isMandatory; reason = $r.Output; duration_ms = $r.DurationMs }
                $checks.Add([ordered]@{
                    check_id = 'W7-4-evidence-and-ai-qa'
                    level = 'Evidence'
                    expected = 'Evidence packager, sandboxed QA CLI, and hidden defect corpus evaluation pass'
                    observed = $r.Output
                    status = $st
                    duration_ms = $r.DurationMs
                    evidence_refs = @('evidence_qa.log')
                    uncovered_levels = @('Live-LLM-QA-Agent')
                })
            }
        }
        'QTest' {
            $exe = if ($BuildDir) {
                $cand1 = Join-Path $BuildDir 'AiCoreTests.exe'
                $cand2 = Join-Path $BuildDir 'bin\Release\AiCoreTests.exe'
                if (Test-Path -LiteralPath $cand1) { $cand1 } else { $cand2 }
            } else {
                Join-Path $root 'build_cmake\bin\Release\AiCoreTests.exe'
            }
            $log = Join-Path $OutDir 'qtest_w7.log'
            if (-not (Test-Path -LiteralPath $exe)) {
                $levelResults[$lvl] = [ordered]@{ status = 'BLOCKED'; mandatory = $isMandatory; reason = "AiCoreTests.exe not found at $exe"; duration_ms = 0 }
                $missingSources.Add([ordered]@{ source = 'AiCoreTests.exe'; reason = "Not built at $exe" })
            } else {
                $prevPath = $env:PATH
                $prevQpa = $env:QT_QPA_PLATFORM
                $prevFontDir = $env:QT_QPA_FONTDIR
                $prevDwg = $env:AICORE_DWG_CORE
                $prevTel = $env:AICORE_TELEMETRY_PATH
                $sw = [System.Diagnostics.Stopwatch]::StartNew()
                try {
                    $qtBin = Join-Path $QtRoot 'bin'
                    $env:PATH = "$qtBin;$prevPath"
                    $env:QT_QPA_PLATFORM = 'offscreen'
                    $env:QT_QPA_FONTDIR = 'C:\Windows\Fonts'
                    if ($ResolvedDwgCore) { $env:AICORE_DWG_CORE = $ResolvedDwgCore }
                    $telDir = Join-Path $OutDir 'telemetry'
                    New-Item -ItemType Directory -Path $telDir -Force | Out-Null
                    $env:AICORE_TELEMETRY_PATH = Join-Path $telDir 'qtest_flight.jsonl'
                    $prevEap = $ErrorActionPreference
                    $ErrorActionPreference = 'Continue'
                    $testArgs = @(
                        'testUserJourneyStartupPreviewAndTenIterations',
                        'testDeliverablesSlotRegistryAndGoldenReplay',
                        'testLiveDwgBuildNoGuiFreezeAndTelemetry',
                        'testVisionWiringAndUnifiedScenarios',
                        'testW7TelemetryPipelineTel01To08',
                        'testIteration8PromptsTelemetryAndAutocadHang',
                        '-o', "$log,txt"
                    )
                    $out = & $exe @testArgs 2>&1
                    $rc = $LASTEXITCODE
                    $ErrorActionPreference = $prevEap
                } finally {
                    $env:PATH = $prevPath
                    $env:QT_QPA_PLATFORM = $prevQpa
                    $env:QT_QPA_FONTDIR = $prevFontDir
                    $env:AICORE_DWG_CORE = $prevDwg
                    $env:AICORE_TELEMETRY_PATH = $prevTel
                    $sw.Stop()
                }
                $totalsLine = ''
                if (Test-Path -LiteralPath $log) {
                    $totalsLine = (Get-Content -LiteralPath $log -Encoding UTF8 | Select-String '^Totals:' | Select-Object -Last 1).Line
                }
                $st = if ($rc -eq 0) { 'PASS' } else { 'FAIL' }
                $obs = if ($totalsLine) { $totalsLine } else { "exit=$rc" }
                $levelResults[$lvl] = [ordered]@{ status = $st; mandatory = $isMandatory; reason = $obs; duration_ms = [int]$sw.ElapsedMilliseconds }
                $checks.Add([ordered]@{
                    check_id = 'W7-1-qtest-suite'
                    level = 'QTest'
                    expected = '4 baseline UX/DWG/Vision QTests + TEL-01..08 + telemetry/hang QTest pass'
                    observed = $obs
                    status = $st
                    duration_ms = [int]$sw.ElapsedMilliseconds
                    evidence_refs = @('qtest_w7.log')
                    uncovered_levels = @('Live-GUI-Input')
                })
            }
        }
        'Gui' {
            $script = if ($GuiSmoke) {
                Join-Path $root 'qa\gui\run_gui_pqa.py'
            } else {
                Join-Path $root 'qa\gui\run_full_gui_pqa.py'
            }
            $scriptRel = if ($GuiSmoke) { 'qa/gui/run_gui_pqa.py' } else { 'qa/gui/run_full_gui_pqa.py' }
            if (-not (Test-Path -LiteralPath $script)) {
                $levelResults[$lvl] = [ordered]@{ status = 'NOT RUN'; mandatory = $isMandatory; reason = "$scriptRel not yet integrated"; duration_ms = 0 }
                $missingSources.Add([ordered]@{ source = $scriptRel; reason = 'Not present in checkout' })
            } elseif (-not $GuiSmoke -and (-not $ResolvedDwgCore -or -not (Test-Path -LiteralPath $ResolvedDwgCore))) {
                $levelResults[$lvl] = [ordered]@{ status = 'BLOCKED'; mandatory = $isMandatory; reason = "AiDwgCore.exe required for full GUI PQA (-DwgCore)"; duration_ms = 0 }
                $missingSources.Add([ordered]@{ source = 'AiDwgCore.exe'; reason = 'Not found (pass -DwgCore or build dwg_core)' })
            } else {
                $guiOutDir = Join-Path $OutDir 'gui_run'
                New-Item -ItemType Directory -Path $guiOutDir -Force | Out-Null
                $log = Join-Path $OutDir 'gui_pqa.log'
                $argsList = @('--out-dir', $guiOutDir, '--qt-bin', (Join-Path $QtRoot 'bin'))
                if ($BuildDir) { $argsList += @('--build-dir', $BuildDir) }
                if ($ResolvedDwgCore) { $argsList += @('--dwg-core', $ResolvedDwgCore) }
                if ($GuiSmoke) { $argsList += @('--smoke-test', '--skip-first-run') }
                $r = Invoke-LoggedPython -ScriptPath $script -ArgsList $argsList -LogFile $log
                $st = if ($r.ExitCode -eq 0) { 'PASS' } elseif ($r.ExitCode -eq 2) { 'BLOCKED' } else { 'FAIL' }
                $levelResults[$lvl] = [ordered]@{ status = $st; mandatory = $isMandatory; reason = $r.Output; duration_ms = $r.DurationMs }
                $checks.Add([ordered]@{
                    check_id = if ($GuiSmoke) { 'W7-2-gui-smoke' } else { 'W7-2-gui-full-pqa' }
                    level = 'Gui'
                    expected = if ($GuiSmoke) {
                        'Live AiEngineer.exe --smoke-test UIA startup, screenshot & telemetry checks pass'
                    } else {
                        'Full live GUI contract PQA-01/02/03/05 passes (visibility transitions, real CAD cancel, single tool exec, 3 active deliverables after Turn 10 & restart restore)'
                    }
                    observed = "exit=$($r.ExitCode); script=$scriptRel; smoke=$GuiSmoke"
                    status = $st
                    duration_ms = $r.DurationMs
                    evidence_refs = @('gui_pqa.log', 'gui_run/ui/full_gui_pqa_report.json')
                    uncovered_levels = if ($GuiSmoke) { @('Interactive-PQA-01-02-03-05') } else { @() }
                })
            }
        }
    }
}

$overall = 'PASS'
foreach ($lvl in $allLevels) {
    $st = $levelResults[$lvl].status
    $mand = $levelResults[$lvl].mandatory
    if ($st -eq 'FAIL') {
        $overall = 'FAIL'
        break
    }
    if ($mand -and ($st -ne 'PASS')) {
        $overall = if ($st -eq 'BLOCKED') { 'BLOCKED' } else { 'INCOMPLETE' }
    }
}

$resultsObj = [ordered]@{
    schema_version = 1
    qa_run_id = $runId
    overall_status = $overall
    levels = $levelResults
    checks = $checks
}
$resultsPath = Join-Path $OutDir 'results.json'
$resultsObj | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $resultsPath -Encoding UTF8

$aicoreSha = (& git -C $root rev-parse --short HEAD 2>$null | Out-String).Trim()
$aicoreBranch = (& git -C $root rev-parse --abbrev-ref HEAD 2>$null | Out-String).Trim()
$filesList = New-Object 'System.Collections.Generic.List[object]'
Get-ChildItem -LiteralPath $OutDir -Recurse -File | Where-Object { $_.Name -ne 'manifest.json' } | ForEach-Object {
    $rel = $_.FullName.Substring($OutDir.Length).TrimStart('\', '/').Replace('\', '/')
    $hash = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $filesList.Add([ordered]@{
        rel_path = $rel
        sha256 = $hash
        bytes = [int64]$_.Length
    })
}

$vprojectSha = 'unavailable'
$vpCandidate = if ($VProjectDir) { $VProjectDir } elseif (Test-Path -LiteralPath 'C:\2_WORK\vproject-w7') { 'C:\2_WORK\vproject-w7' } else { '' }
if ($vpCandidate -and (Test-Path -LiteralPath $vpCandidate)) {
    $vpOut = (& git -C $vpCandidate rev-parse --short HEAD 2>$null | Out-String).Trim()
    if ($vpOut) { $vprojectSha = $vpOut }
}
$binBase = if ($BuildDir) {
    $candRel = Join-Path $BuildDir 'bin\Release'
    if (Test-Path -LiteralPath $candRel) { $candRel } else { $BuildDir }
} else {
    Join-Path $root 'build_cmake\bin\Release'
}
$qtBinDir = Join-Path $QtRoot 'bin'

function Get-BinaryManifestEntry {
    param([string]$Name, [string]$Path)
    if (-not $Path -or -not (Test-Path -LiteralPath $Path)) { return $null }
    $fi = Get-Item -LiteralPath $Path
    $hash = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
    $fvi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
    return [ordered]@{
        name = $Name
        path = $fi.FullName
        sha256 = $hash
        bytes = [int64]$fi.Length
        file_version = [string]$fvi.FileVersion
        product_version = [string]$fvi.ProductVersion
        last_write_utc = $fi.LastWriteTimeUtc.ToString('o')
    }
}

$artHashes = [ordered]@{}
$loadedDlls = New-Object 'System.Collections.Generic.List[object]'
foreach ($pair in @(
    @{ k = 'AiCore.dll'; p = (Join-Path $binBase 'AiCore.dll') },
    @{ k = 'AiCoreUi.dll'; p = (Join-Path $binBase 'AiCoreUi.dll') },
    @{ k = 'AiCoreTests.exe'; p = (Join-Path $binBase 'AiCoreTests.exe') },
    @{ k = 'AiEngineer.exe'; p = (Join-Path $binBase 'AiEngineer.exe') },
    @{ k = 'AiDwgCore.exe'; p = $ResolvedDwgCore },
    @{ k = 'Qt6Core.dll'; p = (Join-Path $qtBinDir 'Qt6Core.dll') },
    @{ k = 'Qt6Gui.dll'; p = (Join-Path $qtBinDir 'Qt6Gui.dll') },
    @{ k = 'Qt6Widgets.dll'; p = (Join-Path $qtBinDir 'Qt6Widgets.dll') },
    @{ k = 'Qt6Network.dll'; p = (Join-Path $qtBinDir 'Qt6Network.dll') },
    @{ k = 'Qt6Pdf.dll'; p = (Join-Path $qtBinDir 'Qt6Pdf.dll') }
)) {
    $entry = Get-BinaryManifestEntry -Name $pair.k -Path $pair.p
    if ($entry) {
        if ($pair.k -like 'Ai*') {
            $artHashes[$pair.k] = $entry.sha256
        }
        $loadedDlls.Add($entry)
    }
}

$manifestObj = [ordered]@{
    schema_version = 1
    qa_run_id = $runId
    scenario = ($Scenario -join ',')
    seed = $Seed
    repos = [ordered]@{
        aicore_sha = if ($aicoreSha) { $aicoreSha } else { 'unknown' }
        aicore_branch = if ($aicoreBranch) { $aicoreBranch } else { 'unknown' }
        aicore_dirty = [bool](& git -C $root status --short 2>$null)
        vproject_sha = $vprojectSha
    }
    artifacts_hashes = $artHashes
    loaded_dlls = $loadedDlls
    data_profile = 'synthetic'
    environment = [ordered]@{
        os = [Environment]::OSVersion.VersionString
        qt_version = (Split-Path -Leaf (Split-Path -Parent $QtRoot))
    }
    started_at_utc = $startedUtc
    finished_at_utc = [DateTime]::UtcNow.ToString('o')
    files = $filesList
    missing_sources = $missingSources
}
$manifestPath = Join-Path $OutDir 'manifest.json'
$manifestObj | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $manifestPath -Encoding UTF8

Write-Host "=== W7 Product Verification ($runId) ==="
Write-Host "Overall: $overall"
foreach ($lvl in $allLevels) {
    $lr = $levelResults[$lvl]
    $mTag = if ($lr.mandatory) { '[MANDATORY]' } else { '[optional]' }
    Write-Host ("  {0,-10} {1,-8} {2,-11} ({3} ms)" -f $lvl, $lr.status, $mTag, $lr.duration_ms)
}
Write-Host "Artifacts: $OutDir"

if ($overall -ne 'PASS') {
    exit 1
}
exit 0
