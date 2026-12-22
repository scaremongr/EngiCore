[CmdletBinding()]
param(
    [string]$CorpusDir = "",
    [string]$OutDir = "",
    [int]$Dpi = 150,
    [ValidateSet("auto", "pdfpig", "pdftoppm", "mutool", "gs")]
    [string]$Rasterizer = "auto",
    [double]$MinSsim = 0.90,
    [double]$MinInkSsim = 0.0,
    [double]$MinTextRecall = 0.90,
    [double]$MaxBboxDriftMm = 5.0,
    [string]$AiDwgCorePath = ""
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($CorpusDir)) {
    if (-not [string]::IsNullOrWhiteSpace($env:AICORE_GOLDEN_CORPUS)) {
        $CorpusDir = $env:AICORE_GOLDEN_CORPUS
    } elseif (-not [string]::IsNullOrWhiteSpace($env:LOCALAPPDATA)) {
        $CorpusDir = Join-Path $env:LOCALAPPDATA "AiCore\golden_corpus"
    }
}

if ([string]::IsNullOrWhiteSpace($CorpusDir) -or -not (Test-Path -LiteralPath $CorpusDir -PathType Container)) {
    Write-Error "Каталог приватного корпуса не найден: '$CorpusDir'. Задайте -CorpusDir или переменную AICORE_GOLDEN_CORPUS."
    exit 1
}

$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($AiDwgCorePath)) {
    $candidates = @(
        (Join-Path $RepoRoot "dwg_core\bin\Release\net8.0\AiDwgCore.exe"),
        (Join-Path $RepoRoot "dwg_core\bin\Release\net8.0\AiDwgCore.dll"),
        (Join-Path $RepoRoot "dwg_core\bin\Release\net48\AiDwgCore.exe"),
        (Join-Path $RepoRoot "dwg_core\bin\Release\AiDwgCore.exe")
    )
    foreach ($cand in $candidates) {
        if (Test-Path -LiteralPath $cand -PathType Leaf) {
            $AiDwgCorePath = $cand
            break
        }
    }
}

if ([string]::IsNullOrWhiteSpace($AiDwgCorePath) -or -not (Test-Path -LiteralPath $AiDwgCorePath -PathType Leaf)) {
    Write-Error "AiDwgCore не найден. Соберите dwg_core (Release) или передайте -AiDwgCorePath."
    exit 1
}

if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $CorpusDir "_report"
}

$cliArgs = @(
    "--verify-corpus", $CorpusDir,
    "--out-dir", $OutDir,
    "--dpi", "$Dpi",
    "--rasterizer", $Rasterizer,
    "--min-ssim", ([string]::Format([System.Globalization.CultureInfo]::InvariantCulture, "{0}", $MinSsim)),
    "--min-ink-ssim", ([string]::Format([System.Globalization.CultureInfo]::InvariantCulture, "{0}", $MinInkSsim)),
    "--min-text-recall", ([string]::Format([System.Globalization.CultureInfo]::InvariantCulture, "{0}", $MinTextRecall)),
    "--max-bbox-drift-mm", ([string]::Format([System.Globalization.CultureInfo]::InvariantCulture, "{0}", $MaxBboxDriftMm))
)

if ($AiDwgCorePath.EndsWith(".dll", [System.StringComparison]::OrdinalIgnoreCase)) {
    $rawOut = & dotnet $AiDwgCorePath @cliArgs
} else {
    $rawOut = & $AiDwgCorePath @cliArgs
}
$exitCode = $LASTEXITCODE

try {
    $parsed = ($rawOut -join "`n") | ConvertFrom-Json
} catch {
    Write-Host ($rawOut -join "`n")
    exit $exitCode
}

if (-not $parsed.ok) {
    Write-Error "Ошибка проверки корпуса: $($parsed.error)"
    exit 1
}

$res = $parsed.result
Write-Host ""
Write-Host "=== AiDwgCore Golden Corpus Report ===" -ForegroundColor Cyan
Write-Host ("Корпус: {0}" -f $res.corpus_dir)
Write-Host ("Всего: {0} | PASS: {1} | FAIL: {2} | ERROR: {3} | Время: {4} мс" -f $res.total_cases, $res.passed_cases, $res.failed_cases, $res.errored_cases, $res.elapsed_ms)

if ($res.by_discipline -and $res.by_discipline.Count -gt 0) {
    Write-Host ""
    Write-Host "По разделам:" -ForegroundColor Cyan
    $res.by_discipline | Format-Table discipline, total, passed, failed, errored, avg_min_ssim, avg_text_recall -AutoSize
}

if ($res.cases -and $res.cases.Count -gt 0) {
    Write-Host "По чертежам:" -ForegroundColor Cyan
    $rows = foreach ($c in $res.cases) {
        [PSCustomObject]@{
            id         = $c.id
            discipline = $c.discipline
            status     = $c.status
            min_ssim   = if ($c.summary) { $c.summary.min_ssim } else { $null }
            ink_ssim   = if ($c.summary) { $c.summary.min_ink_ssim } else { $null }
            text_rec   = if ($c.summary) { $c.summary.min_text_recall } else { $null }
            drift_mm   = if ($c.summary) { $c.summary.max_bbox_drift_mm } else { $null }
            error      = $c.error
        }
    }
    $rows | Format-Table -AutoSize
}

Write-Host ("HTML-отчёт: {0}" -f $res.report_html) -ForegroundColor Green
Write-Host ("JSON-отчёт: {0}" -f $res.report_json) -ForegroundColor Green
exit $exitCode
