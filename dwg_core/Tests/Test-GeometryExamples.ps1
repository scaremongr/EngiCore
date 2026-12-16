# Run after tools/verify.ps1 -Mode Cad. Uses a separate JSON-lines process and synthetic files.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$exe = Join-Path $root 'dwg_core\bin\Release\AiDwgCore.exe'
$matrix = Join-Path $root 'docs\parallel\CAD-actions.md'
$dir = (New-Item -ItemType Directory -Path (Join-Path $root ('artifacts\matrix-' + [guid]::NewGuid()))).FullName
$source = Join-Path $dir 'source.dwg'
$child = Join-Path $dir 'child.dwg'

function Invoke-CadExampleRequests {
    param([object[]]$Requests)
    $lines = $Requests | ForEach-Object { ConvertTo-Json $_ -Depth 12 -Compress }
    $replies = @($lines | & $exe --server | ForEach-Object { ConvertFrom-Json $_ })
    if ($LASTEXITCODE -ne 0 -or $replies.Count -ne $Requests.Count) { throw 'Missing CAD replies' }
    for ($i = 0; $i -lt $Requests.Count; $i++) {
        if ($replies[$i].id -ne $Requests[$i].id) { throw "Response ID mismatch at $i" }
    }
    return $replies
}

$previousTemp = $env:TEMP
$previousTmp = $env:TMP
$previousEncoding = [Console]::OutputEncoding
$OutputEncoding = [Text.UTF8Encoding]::new($false)
try {
    [Console]::OutputEncoding = $OutputEncoding
    $env:TEMP = $dir
    $env:TMP = $dir
    $setup = @(Invoke-CadExampleRequests @(
        @{ id='build'; op='build_drawing'; output_path=$source; auto_resolve_overlaps=$false; entities=@(
            @{ type='line'; p1=@(0,0); p2=@(10,0) }
            @{ type='line'; p1=@(0,10); p2=@(10,10); color=3 }
            @{ type='text'; pos=@(100,100); height=2; text='A' }
            @{ type='text'; pos=@(100,100); height=2; text='B' }
        ) }
        @{ id='handles'; op='query_spatial'; file_path=$source; bbox=@(-20,-20,20,20) }
    ))
    $lines = @($setup[1].result.items | Where-Object { $_.type -eq 'LINE' } | Sort-Object { $_.p1[1] })
    if (!$setup[0].ok -or !$setup[1].ok -or $lines.Count -ne 2) { throw 'Failed to build the example scene' }
    Copy-Item -LiteralPath $source -Destination $child
    $hash = (Get-FileHash -LiteralPath $source).Hash

    $examples = @(foreach ($row in Get-Content -LiteralPath $matrix -Encoding UTF8) {
        if (!$row.StartsWith('| ')) { continue }
        foreach ($match in [regex]::Matches($row, '`(\{"action".+?\})`')) {
            $operation = ConvertFrom-Json $match.Groups[1].Value
            if ($operation.handle) { $operation.handle = $lines[0].handle }
            if ($operation.handles) { $operation.handles = @($lines[0].handle) }
            if ($operation.target_handles) { $operation.target_handles = @($lines[0].handle) }
            if ($operation.source_handle) { $operation.source_handle = $lines[1].handle }
            if ($operation.action -eq 'attach_xref') { $operation.file_path = $child }
            $operation
        }
    })
    if ($examples.Count -ne 19 -or @($examples.action | Sort-Object -Unique).Count -ne 19) {
        throw 'Expected 19 distinct examples'
    }
    $requests = @()
    foreach ($op in $examples) {
        $name = $op.action
        if ($name -notmatch '^[a-z_]+$') { throw 'Invalid example name' }
        $inputFile = if ($name -in 'bind_xref','detach_xref','fix_xref_paths') {
            Join-Path $dir 'attach_xref.dwg'
        } else { $source }
        $outputFile = Join-Path $dir ($name + '.dwg')
        $requests += @{ id=$name; op='modify_geometry'; file_path=$inputFile; output_path=$outputFile
            overwrite_existing=$false; operations=@($op) }
        $requests += @{ id=('read_' + $name); op='inspect'; file_path=$outputFile }
    }
    $rejected = Join-Path $dir 'rejected.dwg'
    $requests += @{ id='warm'; op='query_spatial'; file_path=$source; bbox=@(-20,-20,20,20) }
    $requests += @{ id='before'; op='ping' }
    $requests += @{ id='reject'; op='modify_geometry'; file_path=$source; output_path=$rejected
        overwrite_existing=$false; operations=@(@{ action='move'; dx=2; handle=$lines[0].handle }, @{ action='unknown_edit' }) }
    $requests += @{ id='after'; op='ping' }
    # Unlike an unknown action, a script error occurs after the first operation has been applied in memory.
    $aborted = Join-Path $dir 'aborted.dwg'
    $requests += @{ id='abort'; op='modify_geometry'; file_path=$source; output_path=$aborted
        overwrite_existing=$false; operations=@(@{ action='move'; dx=2; handle=$lines[0].handle },
            @{ action='run_script'; code='cad.line(0,0,1,1); cad.noSuchOperation();' }) }
    $requests += @{ id='recheck'; op='query_spatial'; file_path=$source; bbox=@(-20,-20,20,20) }
    $answers = @(Invoke-CadExampleRequests $requests)
    for ($i = 0; $i -lt $examples.Count; $i++) {
        $edit = $answers[2*$i]
        $read = $answers[2*$i+1]
        if (!$edit.ok -or !$edit.result.saved -or !$read.ok) {
            throw "Example $($edit.id) failed. $($edit.error) $($read.error)"
        }
    }
    $byId = @{}
    foreach ($reply in $answers) { $byId[$reply.id] = $reply }
    if ($byId.reject.ok -or $byId.reject.error -notmatch 'operations\[1\].*unknown_edit' -or
        (Test-Path -LiteralPath $rejected)) { throw 'Invalid mixed batch published or wrong diagnostic' }
    if (!$byId.before.ok -or !$byId.after.ok) { throw 'Cache probe failed' }
    foreach ($key in 'cache_hits','cache_misses','cached_docs') {
        if ($byId.before.result.$key -ne $byId.after.result.$key) { throw "Changed $key" }
    }
    if ($byId.abort.ok -or $byId.abort.error -notmatch 'run_script' -or (Test-Path -LiteralPath $aborted)) {
        throw 'Script failure did not abort the batch'
    }
    if (!$byId.warm.ok -or !$byId.recheck.ok -or $byId.warm.result.matched_count -ne 2 -or
        (ConvertTo-Json $byId.warm.result.items -Depth 10) -ne (ConvertTo-Json $byId.recheck.result.items -Depth 10)) {
        throw 'Failed edit changed the cached scene'
    }
    foreach ($file in $source,$child) {
        if ((Get-FileHash -LiteralPath $file).Hash -ne $hash) { throw "Changed $file" }
    }
    Write-Host "$($examples.Count) geometry examples reopened. Mixed batch and failed script rejected. Hashes and scene unchanged."
} finally {
    [Console]::OutputEncoding = $previousEncoding
    $env:TEMP = $previousTemp
    $env:TMP = $previousTmp
}
