# Use only synthetic files produced by the CAD self-tests in this worktree.
[CmdletBinding()]
param([switch]$Stress)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$fixtures = Join-Path $root 'artifacts\verify\dwg'
$exe = Join-Path $root 'dwg_core\bin\Release\AiDwgCore.exe'
$dir = (New-Item -ItemType Directory -Path (Join-Path $root ('artifacts\elliptic-' + [guid]::NewGuid()))).FullName

function Get-EllipticFixturePath([string]$Pattern) {
    $file = Get-ChildItem -LiteralPath $fixtures -Filter $Pattern -File |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (!$file) { throw "Run the CAD self-tests first. Missing $Pattern" }
    return $file.FullName
}

$oldTemp = $env:TEMP
$oldTmp = $env:TMP
$oldEncoding = [Console]::OutputEncoding
$OutputEncoding = [Text.UTF8Encoding]::new($false)
try {
    [Console]::OutputEncoding = $OutputEncoding
    $env:TEMP = $env:TMP = $dir
    $narrow = Get-EllipticFixturePath 'elliptic_clip_*.dwg'
    $sheet = Get-EllipticFixturePath 'oval_view_*.dwg'
    $second = Get-EllipticFixturePath 'oval_contacts_*.second.dwg'
    $first = $second -replace '\.second\.dwg$', '.dwg'
    $pairCopy = Get-EllipticFixturePath 'conic_pairs_*.copy.dwg'
    $pair = $pairCopy -replace '\.copy\.dwg$', '.dwg'
    $files = @($narrow, $sheet, $first, $second, $pair, $pairCopy)
    $before = (Get-FileHash -LiteralPath $files).Hash -join ','
    $angle = [Math]::PI / 24
    $x0 = 10 * [Math]::Cos($angle)
    $y0 = 5 * [Math]::Sin($angle)
    $expected = @{}
    $queries = @(
        foreach ($i in -60..60) {
            $t = $angle + $i / 15000.0
            $x = 10 * [Math]::Cos($t)
            $y = 5 * [Math]::Sin($t)
            $inside = [int]([Math]::Abs($x - $x0) -le 0.02 -and [Math]::Abs($y - $y0) -le 0.01)
            $expected["radius-$i"] = $inside
            $expected["box-$i"] = $inside
            @{ id = "radius-$i"; op = 'query_spatial'; file_path = $narrow; types = @('CIRCLE')
                center = @($x, $y); radius = 1e-7 }
            @{ id = "box-$i"; op = 'query_spatial'; file_path = $narrow; types = @('CIRCLE')
                bbox = @(($x - 1e-7), ($y - 1e-7), ($x + 1e-7), ($y + 1e-7)) }
            # Model view of a native ellipse. The insert clips below Y = 0.5.
            $u = $i * [Math]::PI / 60
            $y = 2 * [Math]::Sin($u)
            $expected["native-$i"] = [int]($y -ge 0.5)
            @{ id = "native-$i"; op = 'query_spatial'; file_path = $sheet; types = @('ELLIPSE')
                center = @((5 * [Math]::Cos($u)), $y); radius = 1e-7; layout = 'Model' }
        }
        foreach ($gap in @(0, 0.3)) {
            @{ id = "gap-$gap"; op = 'detect_clashes'; file_path = $first; clearance_mm = $gap
                layers_a = @('OVAL'); layers_b = @('PROBE') }
        }
        $parts = foreach ($name in 'OVAL', 'PROBE') {
            $file = if ($name -eq 'OVAL') { $first } else { $second }
            @{ file_path = $file; discipline = $name; include_layers = @($name)
                rotation_deg = 37; scale = 2; offset = @(1200, -500) }
        }
        @{ id = 'joint'; op = 'coordinate_drawings'; drawings = $parts; clearance_mm = 0.6
            render_composite_png = $false; render_top_clashes = 0; output_dir = $dir }
        foreach ($i in -25..25) {
            @{ id = "conic-$i"; op = 'detect_clashes'; file_path = $pair; clearance_mm = 0.25 + $i * 1e-7
                layers_a = @('CONIC_A'); layers_b = @('CONIC_B') }
        }
        if ($Stress) {
            # Repeat both layer orders around the inclusive threshold on the same server.
            foreach ($i in -250..249) {
                foreach ($order in 0, 1) {
                    $layers = @('CONIC_A', 'CONIC_B')
                    @{ id = "conic-stress-$i-$order"; op = 'detect_clashes'; file_path = $pair
                        clearance_mm = 0.25 + $i * 1e-7
                        layers_a = @($layers[$order]); layers_b = @($layers[1 - $order]) }
                }
            }
        }
        foreach ($angle in 0, 17, 37, 90, 123, 180, 220, 270, 317) {
            $drawings = foreach ($name in 'CONIC_A', 'CONIC_B') {
                $file = if ($name -eq 'CONIC_A') { $pair } else { $pairCopy }
                @{ file_path = $file; discipline = $name; include_layers = @($name)
                    rotation_deg = $angle; scale = 2; offset = @(1200, -500) }
            }
            @{ id = "rotated-$angle"; op = 'coordinate_drawings'; drawings = $drawings; clearance_mm = 0.5
                render_composite_png = $false; render_top_clashes = 0; output_dir = $dir }
        }
    )
    $lines = $queries | ForEach-Object { ConvertTo-Json $_ -Compress -Depth 8 }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $answers = @($lines | & $exe --server)
    $timer.Stop()
    if ($LASTEXITCODE -ne 0 -or $answers.Count -ne $queries.Count) { throw 'Missing replies from CAD server' }
    for ($i = 0; $i -lt $answers.Count; $i++) {
        $a = ConvertFrom-Json $answers[$i]
        if (!$a.ok -or $a.id -ne $queries[$i].id) { throw "Reply $i failed - $($a.error)" }
        $r = $a.result
        if ($expected.ContainsKey($a.id)) {
            if ($r.matched_count -ne $expected[$a.id]) { throw "Visibility mismatch at $($a.id)" }
            if ($r.matched_count -eq 1 -and $a.id -like 'radius-*' -and
                ($r.items[0].distance -ne 0 -or ($r.parser_warnings -join ' ') -notmatch 'radius')) {
                throw "Wrong distance or missing scalar radius explanation at $($a.id)"
            }
        } elseif ($a.id -like 'gap-*') {
            $count = if ($queries[$i].clearance_mm -gt 0) { 2 } else { 1 }
            if ($r.hard_clashes_count -ne 1 -or $r.clashes_count -ne $count -or
                ($count -eq 2 -and $r.clashes.distance_mm -notcontains 0.25)) { throw "Wrong contacts at $($a.id)" }
        } elseif ($a.id -like 'conic-*') {
            $count = if ($queries[$i].clearance_mm -ge 0.25) { 4 } else { 3 }
            if ($r.hard_clashes_count -ne 3 -or $r.clashes_count -ne $count -or
                ($count -eq 4 -and $r.clashes.distance_mm -notcontains 0.25) -or $r.parser_warnings.Count) {
                throw "Wrong conic threshold at $($a.id) - $($answers[$i])"
            }
        } elseif ($a.id -like 'rotated-*') {
            if ($r.hard_clashes -ne 3 -or $r.total_clashes -ne 4 -or $r.clearance_violations -ne 1 -or
                $r.clashes.distance_mm -notcontains 0.5 -or $r.parser_warnings.Count) {
                throw "Wrong transformed contacts at $($a.id) - $($answers[$i])"
            }
        } elseif ($a.id -ne 'joint' -or $r.total_clashes -ne 2 -or $r.hard_clashes -ne 1) {
            throw 'Wrong coordinated ellipse clashes'
        }
    }
    if (((Get-FileHash -LiteralPath $files).Hash -join ',') -ne $before) { throw 'Input DWG changed' }
    Write-Host "$($answers.Count) elliptic queries passed in $($timer.ElapsedMilliseconds) ms including startup. Six hashes stable."
} finally {
    $env:TEMP = $oldTemp
    $env:TMP = $oldTmp
    [Console]::OutputEncoding = $oldEncoding
}
