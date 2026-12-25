# Windows PowerShell 5.1+. Idempotent consumer script for fetching, verifying,
# caching, and optionally deploying a prebuilt AiCore SDK package.
[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')]
    [string]$Config = 'Release',
    [string]$ManifestPath = 'aicore-sdk.json',
    [string]$DestRoot = 'third_party\AiCoreSDK',
    [string]$DeployBinDir = '',
    [string]$DeployLibDir = '',
    [string]$DeploySymbolsDir = '',
    [switch]$Force
)

$ErrorActionPreference = 'Stop'

function Verify-SdkManifest {
    param([string]$SdkDir)
    $manifestFile = Join-Path $SdkDir 'sdk_manifest.json'
    if (!(Test-Path -LiteralPath $manifestFile)) {
        return $false
    }
    try {
        $m = Get-Content -LiteralPath $manifestFile -Raw -Encoding UTF8 | ConvertFrom-Json
        if ([int]$m.files_count -ne $m.files.Count) { return $false }
        if (!(Test-Path -LiteralPath (Join-Path $SdkDir 'aicore_sdk.pri'))) { return $false }
        return $true
    } catch {
        return $false
    }
}

function Deploy-SdkPayload {
    param([string]$SdkDir, [string]$Cfg)
    $cfgLower = $Cfg.ToLowerInvariant()
    $binSrc = Join-Path $SdkDir "bin\$cfgLower"
    $libSrc = Join-Path $SdkDir "lib\$cfgLower"

    if ($DeployBinDir) {
        if (!(Test-Path -LiteralPath $binSrc)) {
            throw "SDK configuration '$Cfg' binaries missing at $binSrc"
        }
        New-Item -Path $DeployBinDir -ItemType Directory -Force | Out-Null
        Copy-Item -Path (Join-Path $binSrc '*') -Destination $DeployBinDir -Recurse -Force
        Write-Host "Deployed AiCore SDK ($Cfg) runtime files to: $DeployBinDir"
    }

    if ($DeployLibDir) {
        if (!(Test-Path -LiteralPath $libSrc)) {
            throw "SDK configuration '$Cfg' libraries missing at $libSrc"
        }
        New-Item -Path $DeployLibDir -ItemType Directory -Force | Out-Null
        Get-ChildItem -LiteralPath $libSrc -Filter '*.lib' -File | ForEach-Object {
            Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $DeployLibDir $_.Name) -Force
        }
        Write-Host "Deployed AiCore SDK ($Cfg) import libraries to: $DeployLibDir"
    }

    if ($DeploySymbolsDir) {
        if (!(Test-Path -LiteralPath $libSrc)) {
            throw "SDK configuration '$Cfg' symbols missing at $libSrc"
        }
        New-Item -Path $DeploySymbolsDir -ItemType Directory -Force | Out-Null
        Get-ChildItem -LiteralPath $libSrc -Filter '*.pdb' -File | ForEach-Object {
            Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $DeploySymbolsDir $_.Name) -Force
        }
        Write-Host "Deployed AiCore SDK ($Cfg) PDB symbols to: $DeploySymbolsDir"
    }
}

# 1. Local developer override via AICORE_SDK_DIR
if (-not [string]::IsNullOrWhiteSpace($env:AICORE_SDK_DIR)) {
    $localSdk = $env:AICORE_SDK_DIR.Trim()
    if (!(Verify-SdkManifest -SdkDir $localSdk)) {
        throw "AICORE_SDK_DIR='$localSdk' does not contain a valid AiCore SDK (missing sdk_manifest.json or aicore_sdk.pri)."
    }
    Write-Host "Using local developer AiCore SDK override: $localSdk"
    Deploy-SdkPayload -SdkDir $localSdk -Cfg $Config
    exit 0
}

# 2. Read consumer lock file aicore-sdk.json
if (!(Test-Path -LiteralPath $ManifestPath)) {
    throw "AiCore SDK manifest not found: $ManifestPath (or set AICORE_SDK_DIR for local development)."
}
$cfgJson = Get-Content -LiteralPath $ManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
$version = [string]$cfgJson.version
if ([string]::IsNullOrWhiteSpace($version)) {
    throw "Missing 'version' in $ManifestPath"
}

$cfgLower = $Config.ToLowerInvariant()
$url = ''
$expectedSha = ''
if ($null -ne $cfgJson.configs -and $null -ne $cfgJson.configs.$cfgLower) {
    $url = [string]$cfgJson.configs.$cfgLower.url
    $expectedSha = ([string]$cfgJson.configs.$cfgLower.sha256).Trim().ToLowerInvariant()
} else {
    $url = [string]$cfgJson.url
    $expectedSha = ([string]$cfgJson.sha256).Trim().ToLowerInvariant()
}
if ([string]::IsNullOrWhiteSpace($url)) {
    throw "Missing SDK 'url' for config '$Config' in $ManifestPath"
}

$sdkTargetDir = Join-Path $DestRoot $version
$hasConfigBin = Test-Path -LiteralPath (Join-Path $sdkTargetDir "bin\$cfgLower\AiCore.dll")
if ((-not $Force) -and (Verify-SdkManifest -SdkDir $sdkTargetDir) -and $hasConfigBin) {
    Write-Host "AiCore SDK $version ($Config) already cached at: $sdkTargetDir"
    Deploy-SdkPayload -SdkDir $sdkTargetDir -Cfg $Config
    exit 0
}

$tmpRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("AiCoreSdkFetch_" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -Path $tmpRoot -ItemType Directory -Force | Out-Null
$archiveFile = Join-Path $tmpRoot 'aicore_sdk.zip'

try {
    if (Test-Path -LiteralPath $url) {
        Copy-Item -LiteralPath $url -Destination $archiveFile -Force
    } else {
        $uri = [Uri]$url
        if ($uri.IsFile) {
            Copy-Item -LiteralPath $uri.LocalPath -Destination $archiveFile -Force
        } elseif ($uri.Scheme -ieq 'ftp') {
            $wc = New-Object System.Net.WebClient
            try {
                $wc.DownloadFile($uri, $archiveFile)
            } finally {
                $wc.Dispose()
            }
        } else {
            Invoke-WebRequest -Uri $url -OutFile $archiveFile -UseBasicParsing
        }
    }

    if ($expectedSha) {
        $actualSha = (Get-FileHash -LiteralPath $archiveFile -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($actualSha -ne $expectedSha) {
            throw "SHA-256 verification failed for AiCore SDK $version ($Config): expected $expectedSha, got $actualSha"
        }
        Write-Host "Verified SHA-256: $actualSha"
    }

    if ($Force -and (Test-Path -LiteralPath $sdkTargetDir)) {
        Remove-Item -LiteralPath $sdkTargetDir -Recurse -Force
    }
    New-Item -Path $sdkTargetDir -ItemType Directory -Force | Out-Null
    Expand-Archive -LiteralPath $archiveFile -DestinationPath $sdkTargetDir -Force

    # Handle archives wrapped in a single top-level directory
    if (!(Test-Path -LiteralPath (Join-Path $sdkTargetDir 'sdk_manifest.json'))) {
        $topDirs = @(Get-ChildItem -LiteralPath $sdkTargetDir -Directory)
        if ($topDirs.Count -eq 1 -and (Test-Path -LiteralPath (Join-Path $topDirs[0].FullName 'sdk_manifest.json'))) {
            $nested = $topDirs[0].FullName
            Get-ChildItem -LiteralPath $nested -Force | ForEach-Object {
                Move-Item -LiteralPath $_.FullName -Destination (Join-Path $sdkTargetDir $_.Name) -Force
            }
            Remove-Item -LiteralPath $nested -Recurse -Force
        }
    }

    if (!(Verify-SdkManifest -SdkDir $sdkTargetDir)) {
        throw "Extracted archive does not contain a valid AiCore SDK layout at $sdkTargetDir"
    }

    Write-Host "Fetched AiCore SDK $version ($Config) into: $sdkTargetDir"
    Deploy-SdkPayload -SdkDir $sdkTargetDir -Cfg $Config
} finally {
    if (Test-Path -LiteralPath $tmpRoot) {
        Remove-Item -LiteralPath $tmpRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
