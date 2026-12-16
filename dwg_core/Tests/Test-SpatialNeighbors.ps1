# Run after tools/verify.ps1 -Mode Cad. All drawing files stay in a new artifacts directory.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$dir = (New-Item -ItemType Directory -Path (Join-Path $root ('artifacts\neighbors-' + [guid]::NewGuid()))).FullName
$exe = Join-Path $root 'dwg_core\bin\Release\AiDwgCore.exe'
$source = Join-Path $dir 'grid.dwg'
$oldTemp = $env:TEMP
$oldTmp = $env:TMP
$oldEncoding = [Console]::OutputEncoding
$OutputEncoding = [Text.UTF8Encoding]::new($false)
try {
    [Console]::OutputEncoding = $OutputEncoding
    $env:TMP = $env:TEMP = $dir
    $lines = for ($n = 0; $n -lt 10000; $n++) {
        $x = 10 * ($n % 100)
        $y = 10 * [math]::Floor($n / 100)
        @{ type = 'line'; p1 = @($x, $y); p2 = @(($x + 2), ($y + 2)) }
    }
    $create = @{ id = 'build'; op = 'build_drawing'; auto_resolve_overlaps = $false; output_path = $source; entities = $lines }
    $anchor = @{ id = 'anchor'; op = 'query_spatial'; file_path = $source; bbox = @(500, 500, 502, 502) }
    $setup = @(@($create, $anchor) | ForEach-Object { ConvertTo-Json $_ -Compress -Depth 8 } |
        & $exe --server | ForEach-Object { ConvertFrom-Json $_ })
    if ($LASTEXITCODE -ne 0 -or $setup.Count -ne 2 -or !$setup[0].ok -or !$setup[1].ok -or
        $setup[1].result.indexed_total -ne 10000 -or $setup[1].result.items.Count -ne 1) {
        throw 'Expected 10,000 indexed lines and exactly one anchor'
    }
    $before = (Get-FileHash -LiteralPath $source).Hash
    $handle = $setup[1].result.items[0].handle
    $requests = foreach ($i in 1..11) {
        ConvertTo-Json @{ id = "nearest-$i"; op = 'query_spatial'; file_path = $source
            around_handle = $handle; max_results = 10 } -Compress
    }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $answers = @($requests | & $exe --server)
    $timer.Stop()
    if ($LASTEXITCODE -ne 0 -or $answers.Count -ne $requests.Count) { throw 'Missing query replies' }
    # For a 10-unit grid of diagonals (0,0)..(2,2), distances from the anchor center
    # are sqrt(82), sqrt(162), sqrt(200), sqrt(362), rounded to two decimals on the wire.
    $expected = @(0, 9.06, 9.06, 9.06, 9.06, 12.73, 12.73, 14.14, 14.14, 19.03)
    $order = $null
    for ($i = 0; $i -lt $answers.Count; $i++) {
        $a = ConvertFrom-Json $answers[$i]
        $items = $a.result.items
        if (!$a.ok -or $a.id -ne "nearest-$($i + 1)" -or $items.Count -ne 10 -or $items[0].handle -ne $handle) {
            throw "Invalid result at query $i"
        }
        for ($j = 0; $j -lt $expected.Count; $j++) {
            if ($null -eq $items[$j].distance -or $items[$j].distance -ne $expected[$j]) {
                throw "Unexpected distance at query $i position $j"
            }
        }
        $current = $items.handle -join ','
        if ($null -ne $order -and $order -ne $current) { throw "Unstable ordering at query $i" }
        $order = $current
    }
    if ((Get-FileHash -LiteralPath $source).Hash -ne $before) { throw 'Spatial search modified the DWG' }
    Write-Host "10,000 lines, 11 queries including process startup and DWG load in $($timer.ElapsedMilliseconds) ms. Order and hash stable."
} finally {
    $env:TEMP = $oldTemp
    $env:TMP = $oldTmp
    [Console]::OutputEncoding = $oldEncoding
}
