# Run after tools/verify.ps1 -Mode Cad. Reuse only synthetic fixtures from the self-tests.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$fixtures = Join-Path $root 'artifacts\verify\dwg'
$exe = Join-Path $root 'dwg_core\bin\Release\AiDwgCore.exe'
$dir = (New-Item -ItemType Directory -Path (Join-Path $root ('artifacts\occurrences-' + [guid]::NewGuid()))).FullName
$oldTemp = $env:TEMP
$oldTmp = $env:TMP
$oldEncoding = [Console]::OutputEncoding
$OutputEncoding = [Text.UTF8Encoding]::new($false)
try {
    [Console]::OutputEncoding = $OutputEncoding
    $env:TEMP = $env:TMP = $dir
    $large = Get-ChildItem -LiteralPath $fixtures -Filter 'large_grid_*.dwg' |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    $linked = Get-ChildItem -LiteralPath $fixtures -Filter 'xclip_*.host.dwg' |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (!$large -or !$linked) { throw 'Run the current CAD self-tests first' }
    $clip = $linked.FullName -replace '\.host\.dwg$', '.dwg'
    $files = @($large.FullName, $linked.FullName, $clip)
    $before = (Get-FileHash -LiteralPath $files).Hash -join ','
    $requests = @(
        @{ id = 'limit'; op = 'query_spatial'; file_path = $large.FullName; types = @('LINE') }
        foreach ($row in @(0, 199, 200, 511)) {
            foreach ($column in @(0, 199, 200, 511)) {
                foreach ($shift in @(0, 3)) {
                    $x = 100 + $row * 10 - $shift
                    $y = 196 + $column * 10
                    @{ id = "cell-$row-$column-$shift"; op = 'query_spatial'; file_path = $large.FullName
                        types = @('LINE'); center = @($x, $y); radius = .01 }
                }
            }
        }
        @{ id = 'gap'; op = 'query_spatial'; file_path = $clip; types = @('LINE')
            layers = @('SPAN_LINE'); bbox = @(4, -1, 6, 1) }
        @{ id = 'xref'; op = 'query_spatial'; file_path = $linked.FullName; types = @('LINE')
            layers = @('SPAN_LINE'); center = @(145, 0); radius = 2.1 }
        @{ id = 'xref-hidden'; op = 'query_spatial'; file_path = $linked.FullName; types = @('LINE')
            layers = @('SPAN_LINE'); center = @(145, 0); radius = 1 }
        @{ id = 'clash'; op = 'detect_clashes'; file_path = $clip
            layers_a = @('SPAN_LINE'); layers_b = @('PROBE') }
    )
    $lines = $requests | ForEach-Object { ConvertTo-Json $_ -Depth 8 -Compress }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $answers = @($lines | & $exe --server)
    $timer.Stop()
    if ($LASTEXITCODE -ne 0 -or $answers.Count -ne $requests.Count) { throw 'Missing CAD replies' }
    $maxIndexed = 0
    for ($i = 0; $i -lt $answers.Count; $i++) {
        $q = $requests[$i]
        $a = ConvertFrom-Json $answers[$i]
        if ($a.id -ne $q.id) { throw "Mismatched reply at $i" }
        if ($q.id -eq 'limit') {
            if ($a.ok -ne $false -or $a.error -notmatch '180000' -or $a.result) { throw 'Expected explicit limit failure' }
            continue
        }
        if (!$a.ok) { throw "$($q.id) failed - $($a.error)" }
        $r = $a.result
        switch -Wildcard ($q.id) {
            'cell-*' {
                if ($r.matched_count -ne 1 -or $r.items[0].distance -ne 0 -or
                    $r.items[0].center[0] -ne $q.center[0] -or $r.items[0].center[1] -ne $q.center[1] -or
                    $r.indexed_total -lt 1 -or $r.indexed_total -gt 100 -or
                    ($r.parser_warnings -join ' ') -notmatch 'MINSERT') { throw "Unexpected hit in $($q.id)" }
                $maxIndexed = [Math]::Max([int]$maxIndexed, [int]$r.indexed_total)
            }
            'gap' { if ($r.matched_count -ne 0) { throw 'Hit in hidden span' } }
            'xref-hidden' { if ($r.matched_count -ne 0) { throw 'Hit in hidden Xref span' } }
            'xref' {
                if ($r.matched_count -ne 1 -or $r.items[0].distance -ne 2 -or
                    $r.items[0].p1[0] -ne 138 -or $r.items[0].p2[0] -ne 152 -or
                    $r.items[0].bbox[0] -ne 142 -or $r.items[0].bbox[2] -ne 148) { throw 'Lost nested clip' }
            }
            'clash' { if ($r.hard_clashes_count -ne 2) { throw 'Wrong visible clash count' } }
        }
    }
    if (((Get-FileHash -LiteralPath $files).Hash -join ',') -ne $before) { throw 'Input DWG modified' }
    Write-Host "$($answers.Count) requests in $($timer.ElapsedMilliseconds) ms including startup and limit failure. At most $maxIndexed indexed items per cell query. Hashes stable."
} finally {
    $env:TEMP = $oldTemp
    $env:TMP = $oldTmp
    [Console]::OutputEncoding = $oldEncoding
}
