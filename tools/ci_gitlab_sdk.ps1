# Windows PowerShell 5.1+ GitLab CI helper for building, verifying, and publishing
# prebuilt EngiCore / AiCore SDK archives and standalone packages.
[CmdletBinding()]
param(
    [ValidateSet('ReleaseSdk', 'DebugSdk', 'PortableApps')]
    [string]$Mode = 'ReleaseSdk',
    [string]$QtRoot = 'C:\Qt\6.10.1\msvc2022_64',
    [string]$SharedStoreDir = 'C:\vproj_dep\aicore-sdk',
    [string]$DwgFramework = 'net48'
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$distDir = Join-Path $root 'dist'
New-Item -Path $distDir -ItemType Directory -Force | Out-Null

function Write-Utf8NoBom {
    param([string]$Path, [string]$Content)
    $parent = Split-Path -Parent $Path
    if ($parent -and !(Test-Path -LiteralPath $parent)) {
        New-Item -Path $parent -ItemType Directory -Force | Out-Null
    }
    $enc = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($Path, $Content, $enc)
}

function Write-Sha256Sidecar {
    param([string]$FilePath)
    $hash = (Get-FileHash -LiteralPath $FilePath -Algorithm SHA256).Hash.ToLowerInvariant()
    $name = Split-Path -Leaf $FilePath
    Write-Utf8NoBom -Path "$FilePath.sha256" -Content "$hash  $name`n"
    return $hash
}

function Ensure-CMakeOnPath {
    $existing = Get-Command 'cmake.exe' -ErrorAction SilentlyContinue
    if ($existing -and $existing.Source) { return $existing.Source }
    $candidates = @('C:\Qt\Tools\CMake_64\bin\cmake.exe')
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $vsCmake = & $vswhere -latest -version '[17.0,)' -products '*' -find 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe' | Select-Object -First 1
        if ($vsCmake) { $candidates += $vsCmake }
    }
    foreach ($c in $candidates) {
        if ($c -and (Test-Path -LiteralPath $c)) {
            $env:PATH = "$(Split-Path -Parent $c);$env:PATH"
            return $c
        }
    }
    throw 'cmake.exe not found on PATH or standard Qt/VS 2022 locations.'
}

function Publish-ToSharedStore {
    param(
        [string]$ArchivePath,
        [string]$ConfigLower,
        [string]$Version,
        [string]$QtVer,
        [string]$FullSha,
        [string]$RefName,
        [string]$IsTag
    )
    if ([string]::IsNullOrWhiteSpace($SharedStoreDir)) { return }
    $driveRoot = [System.IO.Path]::GetPathRoot($SharedStoreDir)
    if ($driveRoot -and !(Test-Path -LiteralPath $driveRoot)) {
        Write-Warning "Shared store drive '$driveRoot' not available; skipping publish."
        return
    }
    try {
        $commitDir = Join-Path $SharedStoreDir "commits\$FullSha"
        $releasesDir = Join-Path $SharedStoreDir 'releases'
        New-Item -Path $commitDir, $releasesDir -ItemType Directory -Force | Out-Null

        $archiveName = Split-Path -Leaf $ArchivePath
        $commitDest = Join-Path $commitDir "AiCoreSDK-$ConfigLower.zip"
        Copy-Item -LiteralPath $ArchivePath -Destination $commitDest -Force
        if (Test-Path -LiteralPath "$ArchivePath.sha256") {
            Copy-Item -LiteralPath "$ArchivePath.sha256" -Destination "$commitDest.sha256" -Force
        }

        $relDest = Join-Path $releasesDir $archiveName
        Copy-Item -LiteralPath $ArchivePath -Destination $relDest -Force
        if (Test-Path -LiteralPath "$ArchivePath.sha256") {
            Copy-Item -LiteralPath "$ArchivePath.sha256" -Destination "$relDest.sha256" -Force
        }

        $isPrimaryRef = ($RefName -in @('main', 'master')) -or (-not [string]::IsNullOrWhiteSpace($IsTag))
        if ($isPrimaryRef) {
            $latestDir = Join-Path $SharedStoreDir 'latest-main'
            New-Item -Path $latestDir -ItemType Directory -Force | Out-Null
            $latestName = "AiCoreSDK-win64-msvc2022-qt$QtVer-$ConfigLower.zip"
            $latestDest = Join-Path $latestDir $latestName
            Copy-Item -LiteralPath $ArchivePath -Destination $latestDest -Force
            if (Test-Path -LiteralPath "$ArchivePath.sha256") {
                Copy-Item -LiteralPath "$ArchivePath.sha256" -Destination "$latestDest.sha256" -Force
            }
        }
        Write-Host "Published AiCore SDK ($ConfigLower) to shared store: $SharedStoreDir"
    } catch {
        Write-Warning "Failed to publish SDK to shared store '$SharedStoreDir': $($_.Exception.Message)"
    }
}

function Publish-ToFtpIfEnabled {
    param([string]$FilePath)
    if ($env:AICORE_PUBLISH_FTP -ne '1') { return }
    if ([string]::IsNullOrWhiteSpace($env:VP_DEPS_FTP)) { return }
    $ftpBase = $env:VP_DEPS_FTP.TrimEnd('/')
    $name = Split-Path -Leaf $FilePath
    $ftpUrl = "$ftpBase/aicore-sdk/$name"
    Write-Host "==> Uploading $name to $ftpUrl..."
    & curl.exe -sS --ftp-create-dirs --user admin: -T $FilePath $ftpUrl
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "FTP upload failed for $ftpUrl (exit $LASTEXITCODE)"
    }
}

function Verify-SampleAgainstReleaseZip {
    param([string]$ZipPath, [string]$QtRootDir)
    $tmpRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("AiSdkGitLabVerify_" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
    $unpacked = Join-Path $tmpRoot 'sdk'
    $buildDir = Join-Path $tmpRoot 'qmake_build'
    New-Item -Path $unpacked, $buildDir -ItemType Directory -Force | Out-Null
    try {
        Expand-Archive -LiteralPath $ZipPath -DestinationPath $unpacked -Force
        $samplePro = Join-Path $root 'examples\sdk_dms_host_sample\SdkDmsHostSample.pro'
        $qmakeExe = Join-Path $QtRootDir 'bin\qmake.exe'
        $jomExe = 'C:\Qt\Tools\QtCreator\bin\jom\jom.exe'
        $builder = if (Test-Path -LiteralPath $jomExe) { "`"$jomExe`" -j 4" } else { 'nmake' }
        $sdkFwd = $unpacked.Replace('\', '/')
        $cmdLine = "cd /d `"$buildDir`" && `"$qmakeExe`" `"$samplePro`" -spec win32-msvc CONFIG+=release `"AICORE_SDK_DIR=$sdkFwd`" && $builder"
        cmd.exe /c $cmdLine
        if ($LASTEXITCODE -ne 0) { throw "SdkDmsHostSample qmake build failed ($LASTEXITCODE)" }

        $exe = Join-Path $buildDir 'release\SdkDmsHostSample.exe'
        if (!(Test-Path -LiteralPath $exe)) { $exe = Join-Path $buildDir 'SdkDmsHostSample.exe' }

        $prevPath = $env:PATH
        $prevPlugin = $env:QT_PLUGIN_PATH
        $prevQpa = $env:QT_QPA_PLATFORM
        $prevSdk = $env:AICORE_SDK_DIR
        try {
            $env:PATH = "$(Join-Path $unpacked 'bin\release');$(Join-Path $QtRootDir 'bin');$prevPath"
            $env:QT_PLUGIN_PATH = Join-Path $QtRootDir 'plugins'
            $env:QT_QPA_PLATFORM = 'offscreen'
            $env:AICORE_SDK_DIR = $unpacked
            & $exe --sdk-root $unpacked
            if ($LASTEXITCODE -ne 0) { throw "SdkDmsHostSample run failed ($LASTEXITCODE)" }
        } finally {
            $env:PATH = $prevPath
            if ($null -ne $prevPlugin) { $env:QT_PLUGIN_PATH = $prevPlugin } else { Remove-Item Env:QT_PLUGIN_PATH -ErrorAction SilentlyContinue }
            if ($null -ne $prevQpa) { $env:QT_QPA_PLATFORM = $prevQpa } else { Remove-Item Env:QT_QPA_PLATFORM -ErrorAction SilentlyContinue }
            if ($null -ne $prevSdk) { $env:AICORE_SDK_DIR = $prevSdk } else { Remove-Item Env:AICORE_SDK_DIR -ErrorAction SilentlyContinue }
        }
        Write-Host 'SdkDmsHostSample verified cleanly against unpacked Release SDK ZIP.'
    } finally {
        if (Test-Path -LiteralPath $tmpRoot) {
            Remove-Item -LiteralPath $tmpRoot -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

$QtRoot = (Resolve-Path -LiteralPath $QtRoot).Path
$qmakeExe = Join-Path $QtRoot 'bin\qmake.exe'
$qtVer = (& $qmakeExe -query QT_VERSION 2>$null | Out-String).Trim()
if (-not $qtVer) { $qtVer = '6.10.1' }

$fullSha = (& git -C $root rev-parse HEAD 2>$null | Out-String).Trim()
$shortSha = (& git -C $root rev-parse --short=7 HEAD 2>$null | Out-String).Trim()
$refName = if ($env:CI_COMMIT_REF_NAME) { $env:CI_COMMIT_REF_NAME.Trim() } else { (& git -C $root rev-parse --abbrev-ref HEAD 2>$null | Out-String).Trim() }
$commitTag = if ($env:CI_COMMIT_TAG) { $env:CI_COMMIT_TAG.Trim() } else { '' }

$ver = '1.0.0'
if ($commitTag -match '^v(\d+\.\d+\.\d+(?:[-+][A-Za-z0-9._-]+)?)$') {
    $ver = $Matches[1]
}

Write-Host "==> EngiCore GitLab CI Mode=$Mode version=$ver qt=$qtVer commit=$shortSha ref=$refName"

switch ($Mode) {
    'ReleaseSdk' {
        $stageRoot = Join-Path $root 'artifacts\sdk_gitlab'
        $sdkOut = Join-Path $stageRoot "AiCoreSDK-$ver"
        & (Join-Path $root 'tools\package_sdk.ps1') `
            -Version $ver -Configs Release -QtRoot $QtRoot -DwgFramework $DwgFramework `
            -SplitArchives -OutDir $sdkOut
        if ($LASTEXITCODE -ne 0) { throw "package_sdk.ps1 Release failed ($LASTEXITCODE)" }

        $verZipName = "AiCoreSDK-$ver-win64-msvc2022-qt$qtVer-release.zip"
        $latestZipName = "AiCoreSDK-latest-win64-msvc2022-qt$qtVer-release.zip"
        $srcZip = Join-Path $stageRoot $verZipName
        if (!(Test-Path -LiteralPath $srcZip)) { throw "Expected SDK archive missing: $srcZip" }

        Verify-SampleAgainstReleaseZip -ZipPath $srcZip -QtRootDir $QtRoot

        $distVerZip = Join-Path $distDir $verZipName
        $distLatestZip = Join-Path $distDir $latestZipName
        Copy-Item -LiteralPath $srcZip -Destination $distVerZip -Force
        Copy-Item -LiteralPath $srcZip -Destination $distLatestZip -Force
        $sha = Write-Sha256Sidecar -FilePath $distVerZip
        $null = Write-Sha256Sidecar -FilePath $distLatestZip

        $meta = [PSCustomObject]@{
            version = $ver
            commit = $fullSha
            short_commit = $shortSha
            ref = $refName
            qt_version = $qtVer
            dwg_framework = $DwgFramework
            sha256 = $sha
            archive = $verZipName
            latest_archive = $latestZipName
            built_at_utc = [DateTime]::UtcNow.ToString('o')
        }
        Write-Utf8NoBom -Path (Join-Path $distDir 'aicore-sdk.json') -Content (ConvertTo-Json -InputObject $meta -Depth 4)

        Publish-ToSharedStore -ArchivePath $distVerZip -ConfigLower 'release' -Version $ver -QtVer $qtVer -FullSha $fullSha -RefName $refName -IsTag $commitTag
        Publish-ToFtpIfEnabled -FilePath $distVerZip
        Publish-ToFtpIfEnabled -FilePath "$distVerZip.sha256"
    }

    'DebugSdk' {
        $stageRoot = Join-Path $root 'artifacts\sdk_gitlab'
        $sdkOut = Join-Path $stageRoot "AiCoreSDK-$ver"
        & (Join-Path $root 'tools\package_sdk.ps1') `
            -Version $ver -Configs Debug -QtRoot $QtRoot -DwgFramework $DwgFramework `
            -SplitArchives -SkipTests -OutDir $sdkOut
        if ($LASTEXITCODE -ne 0) { throw "package_sdk.ps1 Debug failed ($LASTEXITCODE)" }

        $verZipName = "AiCoreSDK-$ver-win64-msvc2022-qt$qtVer-debug.zip"
        $latestZipName = "AiCoreSDK-latest-win64-msvc2022-qt$qtVer-debug.zip"
        $srcZip = Join-Path $stageRoot $verZipName
        if (!(Test-Path -LiteralPath $srcZip)) { throw "Expected Debug SDK archive missing: $srcZip" }

        $distVerZip = Join-Path $distDir $verZipName
        $distLatestZip = Join-Path $distDir $latestZipName
        Copy-Item -LiteralPath $srcZip -Destination $distVerZip -Force
        Copy-Item -LiteralPath $srcZip -Destination $distLatestZip -Force
        $null = Write-Sha256Sidecar -FilePath $distVerZip
        $null = Write-Sha256Sidecar -FilePath $distLatestZip

        Publish-ToSharedStore -ArchivePath $distVerZip -ConfigLower 'debug' -Version $ver -QtVer $qtVer -FullSha $fullSha -RefName $refName -IsTag $commitTag
        Publish-ToFtpIfEnabled -FilePath $distVerZip
        Publish-ToFtpIfEnabled -FilePath "$distVerZip.sha256"
    }

    'PortableApps' {
        $null = Ensure-CMakeOnPath
        $dnExe = ''
        foreach ($cand in @(
            (Get-Command 'dotnet.exe' -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source),
            (Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'dotnet\dotnet.exe'),
            (Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Microsoft\dotnet\dotnet.exe'),
            (Join-Path ([Environment]::GetFolderPath('UserProfile')) '.dotnet\dotnet.exe')
        )) {
            if ($cand -and (Test-Path -LiteralPath $cand)) {
                $prev = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
                try {
                    $sdksOut = (& $cand --list-sdks 2>$null | Out-String).Trim()
                    if ($LASTEXITCODE -eq 0 -and -not [string]::IsNullOrWhiteSpace($sdksOut)) { $dnExe = $cand; break }
                } finally { $ErrorActionPreference = $prev }
            }
        }
        if ($dnExe) {
            & $dnExe build (Join-Path $root 'dwg_core\AiDwgCore.csproj') -c Release -f $DwgFramework -p:Platform=x64 "-p:TargetFrameworks=$DwgFramework" -p:AiDwgCoreDeployDir= -v minimal --nologo
            if ($LASTEXITCODE -ne 0) { throw "AiDwgCore Release build failed ($LASTEXITCODE)" }
        } else {
            $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
            $msbuild = & $vswhere -latest -version '[17.0,)' -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\Current\Bin\MSBuild.exe' | Select-Object -First 1
            if (-not $msbuild) { throw 'Neither .NET SDK (dotnet) nor MSBuild.exe (.NET Framework 4.8) found.' }
            & $msbuild (Join-Path $root 'dwg_core\AiDwgCore.csproj') /restore /t:Build /p:Configuration=Release /p:Platform=x64 "/p:TargetFrameworks=$DwgFramework" /p:AiDwgCoreDeployDir= /verbosity:minimal
            if ($LASTEXITCODE -ne 0) { throw "AiDwgCore Release build failed ($LASTEXITCODE)" }
        }

        $buildDir = Join-Path $root 'build_gitlab_apps'
        $effPar = [Math]::Min(16, [Math]::Max(2, [Environment]::ProcessorCount))
        & cmake -S $root -B $buildDir -G 'Visual Studio 17 2022' -A x64 -T host=x64 `
            "-DCMAKE_PREFIX_PATH=$QtRoot" `
            -DAICORE_BUILD_UI=ON -DAICORE_BUILD_APP=ON -DAICORE_BUILD_CLI=ON -DAICORE_BUILD_TESTS=OFF -DAICORE_BUILD_SHARED=ON
        if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }
        & cmake --build $buildDir --config Release --target AiCore AiCoreUi AiEngineer AiCoreCheck --parallel $effPar
        if ($LASTEXITCODE -ne 0) { throw "CMake build failed ($LASTEXITCODE)" }

        $guiZip = Join-Path $distDir "AiEngineer-$ver-win64-portable.zip"
        $cliZip = Join-Path $distDir "AiCoreCheck-$ver-win64-cli-mcp.zip"
        & (Join-Path $root 'tools\package_release.ps1') -Version $ver -QtRoot $QtRoot -BuildDir $buildDir -DwgFramework $DwgFramework -SmokeTestBundle -ZipPath $guiZip
        if ($LASTEXITCODE -ne 0) { throw "Portable GUI packaging failed ($LASTEXITCODE)" }
        & (Join-Path $root 'tools\package_release.ps1') -Version $ver -QtRoot $QtRoot -BuildDir $buildDir -DwgFramework $DwgFramework -HeadlessOnly -SmokeTestBundle -ZipPath $cliZip
        if ($LASTEXITCODE -ne 0) { throw "CLI/MCP packaging failed ($LASTEXITCODE)" }
    }
}
