# W7-2: External Windows UI Automation Driver
# Uses .NET UIAutomationClient / UIAutomationTypes / System.Windows.Forms / System.Drawing.
# Strictly targets ONLY the exact -TargetPid process (or the exact child process spawned by
# -Action launch-and-inspect); never interacts with unrelated windows.

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('inspect', 'probe-latency', 'click-and-verify', 'launch-and-inspect', 'send-chat', 'send-hotkey')]
    [string]$Action,

    [int]$TargetPid = 0,

    [int]$TimeoutMs = 15000,
    [string]$OutDir = '',
    [string]$JsonOut = '',

    # Window selection filters (optional; useful when a process opens multiple top-level windows)
    [string]$WindowClassName = '',
    [string]$WindowTitleContains = '',
    [int]$MaxElements = 500,

    # launch-and-inspect parameters (for short-lived processes such as --smoke-test)
    [string]$LaunchExe = '',
    [string]$LaunchArgs = '',
    [int]$SettleMs = 80,
    [switch]$UiaFirst,
    [string]$ScreenshotPrefix = 'action',

    # probe-latency parameters
    [int]$DurationMs = 2000,
    [int]$IntervalMs = 50,

    # click-and-verify parameters
    [string]$AutomationId = '',
    [string]$AutomationIdSuffix = '',
    [string]$ElementName = '',
    [string]$NameContains = '',
    [string]$VerifyAutomationId = '',
    [string]$VerifyAutomationIdSuffix = '',
    [string]$ExpectedTextContains = '',

    # send-chat parameters
    [string]$InputText = '',
    [int]$WaitReplyMs = 12000
)

$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public static class W7Win32Native {
    public const uint WM_NULL = 0x0000;
    public const uint BM_CLICK = 0x00F5;
    public const uint SMTO_BLOCK = 0x0001;
    public const uint SMTO_ABORTIFHUNG = 0x0002;
    public const uint PW_RENDERFULLCONTENT = 0x00000002;

    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Auto)]
    public static extern bool PostMessage(IntPtr hWnd, uint Msg, UIntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();

    [StructLayout(LayoutKind.Sequential)]
    public struct RECT {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }

    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Auto)]
    public static extern IntPtr SendMessageTimeout(
        IntPtr hWnd,
        uint Msg,
        UIntPtr wParam,
        IntPtr lParam,
        uint fuFlags,
        uint uTimeout,
        out UIntPtr lpdwResult
    );

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool PrintWindow(IntPtr hWnd, IntPtr hdcBlt, uint nFlags);

    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern uint GetDpiForWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern uint GetDpiForSystem();

    [DllImport("user32.dll")]
    public static extern bool SetProcessDpiAwarenessContext(IntPtr dpiContext);

    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetWindowText(IntPtr hWnd, StringBuilder lpString, int nMaxCount);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetClassName(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);
}
"@ -Language CSharp

# Opt into Per-Monitor V2 DPI awareness for accurate physical coordinates and DPI reporting
try {
    [void][W7Win32Native]::SetProcessDpiAwarenessContext([IntPtr](-4))
} catch {
    # Ignore if already set in host process
}

function Emit-Result {
    param([hashtable]$Payload, [int]$ExitCode = 0)
    $json = $Payload | ConvertTo-Json -Depth 10
    if ($JsonOut) {
        $parent = Split-Path -Parent $JsonOut
        if ($parent -and -not (Test-Path -LiteralPath $parent)) {
            New-Item -ItemType Directory -Path $parent -Force | Out-Null
        }
        $json | Set-Content -LiteralPath $JsonOut -Encoding UTF8
    }
    Write-Output $json
    exit $ExitCode
}

function Get-VisibleTopLevelWindowsForPid {
    param([int]$PidToFind)
    $target = [uint32]$PidToFind
    $list = New-Object 'System.Collections.Generic.List[object]'
    $cb = [W7Win32Native+EnumWindowsProc]{
        param($h, $lp)
        $p = [uint32]0
        [void][W7Win32Native]::GetWindowThreadProcessId($h, [ref]$p)
        if ($p -eq $target -and [W7Win32Native]::IsWindowVisible($h)) {
            $r = New-Object W7Win32Native+RECT
            if ([W7Win32Native]::GetWindowRect($h, [ref]$r)) {
                $w = $r.Right - $r.Left
                $ht = $r.Bottom - $r.Top
                if ($w -gt 50 -and $ht -gt 50) {
                    $sbT = New-Object System.Text.StringBuilder 512
                    $sbC = New-Object System.Text.StringBuilder 256
                    [void][W7Win32Native]::GetWindowText($h, $sbT, 512)
                    [void][W7Win32Native]::GetClassName($h, $sbC, 256)
                    $list.Add([ordered]@{
                        hwnd = $h.ToInt64()
                        title = $sbT.ToString()
                        win32_class = $sbC.ToString()
                        width = $w
                        height = $ht
                        area = ([int64]$w * [int64]$ht)
                    })
                }
            }
        }
        return $true
    }
    [void][W7Win32Native]::EnumWindows($cb, [IntPtr]::Zero)
    return $list
}

function Select-TargetWindow {
    param([int]$PidToFind, [int]$WaitTimeoutMs, [string]$ClassFilter, [string]$TitleFilter)
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $cond = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ProcessIdProperty,
        $PidToFind
    )
    while ($sw.ElapsedMilliseconds -lt $WaitTimeoutMs) {
        $proc = Get-Process -Id $PidToFind -ErrorAction SilentlyContinue
        if (-not $proc) {
            return $null
        }
        $wins = [System.Windows.Automation.AutomationElement]::RootElement.FindAll(
            [System.Windows.Automation.TreeScope]::Children,
            $cond
        )
        $candidates = New-Object 'System.Collections.Generic.List[object]'
        if ($wins -and $wins.Count -gt 0) {
            for ($i = 0; $i -lt $wins.Count; $i++) {
                $w = $wins.Item($i)
                try {
                    $hwnd = $w.Current.NativeWindowHandle
                    $rect = $w.Current.BoundingRectangle
                    if ($hwnd -ne 0 -and -not [double]::IsInfinity($rect.Width) -and $rect.Width -gt 50 -and $rect.Height -gt 50) {
                        $cls = [string]$w.Current.ClassName
                        $title = [string]$w.Current.Name
                        if ($ClassFilter -and $cls -ne $ClassFilter) { continue }
                        if ($TitleFilter -and -not $title.Contains($TitleFilter)) { continue }
                        $isMain = if ($cls -match 'MainWindow' -or $title -match 'AiEngineer') { 1 } else { 0 }
                        $area = [double]$rect.Width * [double]$rect.Height
                        $candidates.Add([pscustomobject]@{
                            element = $w
                            is_main = $isMain
                            area = $area
                        })
                    }
                } catch {
                    # Window may still be initializing
                }
            }
        }
        if ($candidates.Count -gt 0) {
            $best = $candidates | Sort-Object -Property @{ Expression = 'is_main'; Descending = $true }, @{ Expression = 'area'; Descending = $true } | Select-Object -First 1
            return $best.element
        }
        Start-Sleep -Milliseconds 30
    }
    return $null
}

function Get-ElementRectObj {
    param([System.Windows.Rect]$Rect)
    if ([double]::IsInfinity($Rect.X) -or [double]::IsNaN($Rect.X)) {
        return [ordered]@{ x = 0; y = 0; width = 0; height = 0; valid = $false }
    }
    return [ordered]@{
        x = [int][Math]::Round($Rect.X)
        y = [int][Math]::Round($Rect.Y)
        width = [int][Math]::Round($Rect.Width)
        height = [int][Math]::Round($Rect.Height)
        valid = $true
    }
}

function Get-ElementTextValue {
    param([System.Windows.Automation.AutomationElement]$El)
    if (-not $El) { return '' }
    $val = ''
    try {
        $vp = $null
        if ($El.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$vp)) {
            $val = [string]$vp.Current.Value
        }
    } catch { }
    if ($val) { return $val }
    try {
        $tp = $null
        if ($El.TryGetCurrentPattern([System.Windows.Automation.TextPattern]::Pattern, [ref]$tp)) {
            $val = [string]$tp.DocumentRange.GetText(-1)
        }
    } catch { }
    if ($val) { return $val }
    try {
        return [string]$El.Current.Name
    } catch {
        return ''
    }
}

function Get-BitmapFrameStats {
    param([System.Drawing.Bitmap]$Bmp)
    $nonBlack = 0
    $total = 0
    $colorCounts = @{}
    $maxColorCount = 0
    $step = 16
    for ($y = 0; $y -lt $Bmp.Height; $y += $step) {
        for ($x = 0; $x -lt $Bmp.Width; $x += $step) {
            $c = $Bmp.GetPixel($x, $y)
            $total++
            if ($c.R -gt 8 -or $c.G -gt 8 -or $c.B -gt 8) {
                $nonBlack++
            }
            $bucket = (([int]$c.R -shr 4) -shl 8) -bor (([int]$c.G -shr 4) -shl 4) -bor ([int]$c.B -shr 4)
            if ($colorCounts.ContainsKey($bucket)) {
                $cnt = $colorCounts[$bucket] + 1
            } else {
                $cnt = 1
            }
            $colorCounts[$bucket] = $cnt
            if ($cnt -gt $maxColorCount) { $maxColorCount = $cnt }
        }
    }
    if ($total -le 0) {
        return [ordered]@{ non_black_pct = 0.0; dominant_color_pct = 100.0; blank_detected = $true }
    }
    $nbPct = [Math]::Round(100.0 * $nonBlack / $total, 2)
    $domPct = [Math]::Round(100.0 * $maxColorCount / $total, 2)
    return [ordered]@{
        non_black_pct = $nbPct
        dominant_color_pct = $domPct
        blank_detected = ($nbPct -lt 0.5 -or $domPct -gt 96.0)
    }
}

function Capture-WindowScreenshot {
    param(
        [IntPtr]$Hwnd,
        [string]$FilePath
    )
    if (-not $FilePath) { return $null }
    $parent = Split-Path -Parent $FilePath
    if ($parent -and -not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Path $parent -Force | Out-Null
    }
    $rect = New-Object W7Win32Native+RECT
    $okRect = [W7Win32Native]::GetWindowRect($Hwnd, [ref]$rect)
    if (-not $okRect) { return $null }
    $w = [Math]::Max(1, $rect.Right - $rect.Left)
    $h = [Math]::Max(1, $rect.Bottom - $rect.Top)

    $captureMethod = 'printwindow_full'
    $printOk = $false
    $nonBlackPct = 0.0
    $bmp = New-Object System.Drawing.Bitmap($w, $h, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    try {
        $gfx = [System.Drawing.Graphics]::FromImage($bmp)
        try {
            $hdc = $gfx.GetHdc()
            try {
                $printOk = [W7Win32Native]::PrintWindow($Hwnd, $hdc, [W7Win32Native]::PW_RENDERFULLCONTENT)
                if (-not $printOk) {
                    $captureMethod = 'printwindow_basic'
                    $printOk = [W7Win32Native]::PrintWindow($Hwnd, $hdc, 0)
                }
            } finally {
                $gfx.ReleaseHdc($hdc)
            }
            if (-not $printOk) {
                $captureMethod = 'copy_from_screen'
                $gfx.CopyFromScreen($rect.Left, $rect.Top, 0, 0, (New-Object System.Drawing.Size($w, $h)))
            }
        } finally {
            $gfx.Dispose()
        }
        $frameStats = Get-BitmapFrameStats -Bmp $bmp
        $bmp.Save($FilePath, [System.Drawing.Imaging.ImageFormat]::Png)
    } finally {
        $bmp.Dispose()
    }
    return [ordered]@{
        path = $FilePath
        width = $w
        height = $h
        bytes = (Get-Item -LiteralPath $FilePath).Length
        print_ok = $printOk
        capture_method = $captureMethod
        non_black_pct = $frameStats.non_black_pct
        dominant_color_pct = $frameStats.dominant_color_pct
        blank_detected = $frameStats.blank_detected
    }
}

function Get-DisplayAndDpiInfo {
    param([IntPtr]$Hwnd)
    $screen = [System.Windows.Forms.Screen]::FromHandle($Hwnd)
    if (-not $screen) {
        $screen = [System.Windows.Forms.Screen]::PrimaryScreen
    }
    $winDpi = 96
    $sysDpi = 96
    try {
        $d = [W7Win32Native]::GetDpiForWindow($Hwnd)
        if ($d -gt 0) { $winDpi = [int]$d }
    } catch { }
    try {
        $ds = [W7Win32Native]::GetDpiForSystem()
        if ($ds -gt 0) { $sysDpi = [int]$ds }
    } catch { }
    $effectiveDpi = if ($winDpi -ne 96) { $winDpi } else { $sysDpi }
    $scalePct = [int][Math]::Round(($effectiveDpi / 96.0) * 100.0)
    return [ordered]@{
        screen = [ordered]@{
            device_name = $screen.DeviceName
            width = $screen.Bounds.Width
            height = $screen.Bounds.Height
            working_width = $screen.WorkingArea.Width
            working_height = $screen.WorkingArea.Height
            bits_per_pixel = $screen.BitsPerPixel
        }
        dpi = [ordered]@{
            window_dpi = $winDpi
            system_dpi = $sysDpi
            effective_dpi = $effectiveDpi
            scale_percent = $scalePct
        }
    }
}

function Dump-UiaSubtree {
    param(
        [System.Windows.Automation.AutomationElement]$Root,
        [int]$NodeLimit
    )
    $elements = New-Object 'System.Collections.Generic.List[object]'
    $totalCount = 0
    try {
        $all = $Root.FindAll(
            [System.Windows.Automation.TreeScope]::Subtree,
            [System.Windows.Automation.Condition]::TrueCondition
        )
        $totalCount = $all.Count
        $limit = [Math]::Min($all.Count, $NodeLimit)
        for ($i = 0; $i -lt $limit; $i++) {
            $el = $all.Item($i)
            try {
                $ct = $el.Current.ControlType.ProgrammaticName
                if ($ct -and $ct.StartsWith('ControlType.')) {
                    $ct = $ct.Substring('ControlType.'.Length)
                }
                $elements.Add([ordered]@{
                    Name = [string]$el.Current.Name
                    ControlType = [string]$ct
                    AutomationId = [string]$el.Current.AutomationId
                    ClassName = [string]$el.Current.ClassName
                    IsEnabled = [bool]$el.Current.IsEnabled
                    IsOffscreen = [bool]$el.Current.IsOffscreen
                    BoundingRectangle = (Get-ElementRectObj -Rect $el.Current.BoundingRectangle)
                })
            } catch {
                # Skip transient element
            }
        }
    } catch {
        # Return whatever was collected
    }
    return [ordered]@{
        elements = $elements
        total_count = $totalCount
        truncated = ($totalCount -gt $NodeLimit)
    }
}

function Find-ChildElement {
    param(
        [System.Windows.Automation.AutomationElement]$Root,
        [string]$AutoId,
        [string]$AutoIdSuffix,
        [string]$Name,
        [string]$SubName
    )
    if ($AutoId) {
        $c = New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::AutomationIdProperty,
            $AutoId
        )
        $found = $Root.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $c)
        if ($found) { return $found }
    }
    if ($Name) {
        $c = New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::NameProperty,
            $Name
        )
        $found = $Root.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $c)
        if ($found) { return $found }
    }
    if ($AutoIdSuffix -or $SubName) {
        try {
            $all = $Root.FindAll(
                [System.Windows.Automation.TreeScope]::Descendants,
                [System.Windows.Automation.Condition]::TrueCondition
            )
        } catch {
            return $null
        }
        $dotSuffix = if ($AutoIdSuffix) { ".$AutoIdSuffix" } else { '' }
        for ($i = 0; $i -lt $all.Count; $i++) {
            $el = $all.Item($i)
            try {
                $aidStr = [string]$el.Current.AutomationId
                $nmStr = [string]$el.Current.Name
                $idMatch = (-not $AutoIdSuffix) -or (
                    ($aidStr -eq $AutoIdSuffix) -or
                    $aidStr.EndsWith($dotSuffix)
                )
                $nameMatch = (-not $SubName) -or $nmStr.Contains($SubName)
                if ($idMatch -and $nameMatch) { return $el }
            } catch {
                # Skip transient element
            }
        }
    }
    return $null
}

# Handle launch-and-inspect inline so short-lived processes (e.g. --smoke-test) are caught before exit
if ($Action -eq 'launch-and-inspect') {
    if (-not $LaunchExe -or -not (Test-Path -LiteralPath $LaunchExe)) {
        Emit-Result -Payload ([ordered]@{
            status = 'FAIL'
            action = 'launch-and-inspect'
            error = "LaunchExe not found: '$LaunchExe'"
            timestamp_utc = [DateTime]::UtcNow.ToString('o')
        }) -ExitCode 1
    }

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $LaunchExe
    $psi.Arguments = $LaunchArgs
    $psi.UseShellExecute = $false
    $proc = [System.Diagnostics.Process]::Start($psi)
    $spawnedPid = [int]$proc.Id
    $firstWindowMs = $null
    $targetHwnd = [IntPtr]::Zero
    $allSeen = @{}
    $topWindows = New-Object 'System.Collections.Generic.List[object]'

    while (-not $proc.HasExited -and $sw.ElapsedMilliseconds -lt $TimeoutMs) {
        $wins = Get-VisibleTopLevelWindowsForPid -PidToFind $spawnedPid
        foreach ($w in $wins) {
            $k = $w.hwnd.ToString()
            if (-not $allSeen.ContainsKey($k)) {
                $allSeen[$k] = $true
                $topWindows.Add($w)
            }
            if ($targetHwnd -eq [IntPtr]::Zero) {
                $titleOk = (-not $WindowTitleContains) -or ([string]$w.title).Contains($WindowTitleContains)
                $classOk = (-not $WindowClassName) -or ([string]$w.win32_class -eq $WindowClassName)
                if ($titleOk -and $classOk) {
                    $targetHwnd = [IntPtr]$w.hwnd
                    $firstWindowMs = [int]$sw.ElapsedMilliseconds
                }
            }
        }
        if ($targetHwnd -ne [IntPtr]::Zero) { break }
        Start-Sleep -Milliseconds 15
    }

    if ($targetHwnd -eq [IntPtr]::Zero) {
        $exited = $proc.HasExited
        $code = if ($exited) { $proc.ExitCode } else { $null }
        if (-not $exited) {
            try { $proc.Kill() } catch {}
        }
        Emit-Result -Payload ([ordered]@{
            status = 'FAIL'
            action = 'launch-and-inspect'
            pid = $spawnedPid
            error = "No matching visible window for launched PID $spawnedPid within ${TimeoutMs}ms (exited=$exited, exit_code=$code)"
            windows_seen = $topWindows
            timestamp_utc = [DateTime]::UtcNow.ToString('o')
        }) -ExitCode 1
    }

    $displayInfo = Get-DisplayAndDpiInfo -Hwnd $targetHwnd
    $shotInfo = $null
    $winTitle = ''
    $winClass = ''
    $dump = [ordered]@{ elements = @(); total_count = 0; truncated = $false }
    if ($UiaFirst) {
        if (-not $proc.HasExited) {
            try {
                $uiaWin = [System.Windows.Automation.AutomationElement]::FromHandle($targetHwnd)
                $winTitle = [string]$uiaWin.Current.Name
                $winClass = [string]$uiaWin.Current.ClassName
                $dump = Dump-UiaSubtree -Root $uiaWin -NodeLimit $MaxElements
            } catch {
                # Window may have started closing
            }
        }
        if ($SettleMs -gt 0 -and -not $proc.HasExited) {
            Start-Sleep -Milliseconds $SettleMs
        }
        if ($OutDir -and -not $proc.HasExited) {
            $shotPath = Join-Path $OutDir ("{0}_pid_{1}.png" -f $ScreenshotPrefix, $spawnedPid)
            $shotInfo = Capture-WindowScreenshot -Hwnd $targetHwnd -FilePath $shotPath
        }
    } else {
        if ($SettleMs -gt 0 -and -not $proc.HasExited) {
            Start-Sleep -Milliseconds $SettleMs
        }
        if ($OutDir -and -not $proc.HasExited) {
            $shotPath = Join-Path $OutDir ("{0}_pid_{1}.png" -f $ScreenshotPrefix, $spawnedPid)
            $shotInfo = Capture-WindowScreenshot -Hwnd $targetHwnd -FilePath $shotPath
        }
        if (-not $proc.HasExited) {
            try {
                $uiaWin = [System.Windows.Automation.AutomationElement]::FromHandle($targetHwnd)
                $winTitle = [string]$uiaWin.Current.Name
                $winClass = [string]$uiaWin.Current.ClassName
                $dump = Dump-UiaSubtree -Root $uiaWin -NodeLimit $MaxElements
            } catch {
                # Window may have started closing right after screenshot
            }
        }
    }
    if (-not $winTitle -and $topWindows.Count -gt 0) {
        $winTitle = [string]$topWindows[0].title
    }

    # Wait briefly for natural exit if this was a smoke test; otherwise leave clean termination to caller
    $naturalExit = $false
    $exitCode = $null
    if ($LaunchArgs -match '--smoke-test') {
        if ($proc.WaitForExit(10000)) {
            $naturalExit = $true
            $exitCode = [int]$proc.ExitCode
        } else {
            try { $proc.Kill() } catch {}
        }
    } elseif ($proc.HasExited) {
        $naturalExit = $true
        $exitCode = [int]$proc.ExitCode
    }
    $sw.Stop()

    $ok = ($dump.elements.Count -gt 0) -or ($shotInfo -and $shotInfo.blank_detected -eq $false)
    Emit-Result -Payload ([ordered]@{
        status = if ($ok) { 'PASS' } else { 'FAIL' }
        action = 'launch-and-inspect'
        pid = $spawnedPid
        hwnd = $targetHwnd.ToInt64()
        window_title = $winTitle
        window_class = $winClass
        first_window_ms = $firstWindowMs
        total_elapsed_ms = [int]$sw.ElapsedMilliseconds
        natural_exit = $naturalExit
        exit_code = $exitCode
        windows_seen = $topWindows
        timestamp_utc = [DateTime]::UtcNow.ToString('o')
        screen = $displayInfo.screen
        dpi = $displayInfo.dpi
        screenshot = $shotInfo
        element_count = $dump.elements.Count
        total_uia_count = $dump.total_count
        truncated = $dump.truncated
        elements = $dump.elements
    }) -ExitCode $(if ($ok) { 0 } else { 1 })
}

# Standard actions require a valid TargetPid
if ($TargetPid -le 0) {
    Emit-Result -Payload ([ordered]@{
        status = 'FAIL'
        action = $Action
        error = "Valid -TargetPid is required for action '$Action'"
        timestamp_utc = [DateTime]::UtcNow.ToString('o')
    }) -ExitCode 1
}

# Locate target window strictly by exact PID
$window = Select-TargetWindow -PidToFind $TargetPid -WaitTimeoutMs $TimeoutMs -ClassFilter $WindowClassName -TitleFilter $WindowTitleContains
if (-not $window) {
    Emit-Result -Payload ([ordered]@{
        status = 'FAIL'
        action = $Action
        pid = $TargetPid
        error = "Target window for PID $TargetPid not found within ${TimeoutMs}ms"
        timestamp_utc = [DateTime]::UtcNow.ToString('o')
    }) -ExitCode 1
}

$hwnd = [IntPtr]$window.Current.NativeWindowHandle
$winTitle = [string]$window.Current.Name
$winClass = [string]$window.Current.ClassName
$displayInfo = Get-DisplayAndDpiInfo -Hwnd $hwnd

switch ($Action) {
    'inspect' {
        $topWindows = Get-VisibleTopLevelWindowsForPid -PidToFind $TargetPid
        # Capture screenshot first so short-lived windows still produce a valid frame
        $shotInfo = $null
        if ($OutDir) {
            $shotPath = Join-Path $OutDir ("inspect_pid_{0}.png" -f $TargetPid)
            $shotInfo = Capture-WindowScreenshot -Hwnd $hwnd -FilePath $shotPath
        }
        $dump = Dump-UiaSubtree -Root $window -NodeLimit $MaxElements

        Emit-Result -Payload ([ordered]@{
            status = 'PASS'
            action = 'inspect'
            pid = $TargetPid
            hwnd = $hwnd.ToInt64()
            window_title = $winTitle
            window_class = $winClass
            windows_seen = $topWindows
            timestamp_utc = [DateTime]::UtcNow.ToString('o')
            screen = $displayInfo.screen
            dpi = $displayInfo.dpi
            screenshot = $shotInfo
            element_count = $dump.elements.Count
            total_uia_count = $dump.total_count
            truncated = $dump.truncated
            elements = $dump.elements
        }) -ExitCode 0
    }

    'probe-latency' {
        $samples = New-Object 'System.Collections.Generic.List[double]'
        $stalls350 = 0
        $stalls600 = 0
        $probeErrors = 0
        $processAlive = $true

        $totalSw = [System.Diagnostics.Stopwatch]::StartNew()
        while ($totalSw.ElapsedMilliseconds -lt $DurationMs) {
            $proc = Get-Process -Id $TargetPid -ErrorAction SilentlyContinue
            if (-not $proc) {
                $processAlive = $false
                break
            }

            $iterSw = [System.Diagnostics.Stopwatch]::StartNew()
            try {
                $res = [UIntPtr]::Zero
                $ret = [W7Win32Native]::SendMessageTimeout(
                    $hwnd,
                    [W7Win32Native]::WM_NULL,
                    [UIntPtr]::Zero,
                    [IntPtr]::Zero,
                    ([W7Win32Native]::SMTO_BLOCK -bor [W7Win32Native]::SMTO_ABORTIFHUNG),
                    5000,
                    [ref]$res
                )
                # Also perform a lightweight UI Automation property ping
                $null = $window.Current.Name
                $iterSw.Stop()
                $ms = [Math]::Round($iterSw.Elapsed.TotalMilliseconds, 2)
                $samples.Add($ms)
                if ($ms -gt 350.0) { $stalls350++ }
                if ($ms -ge 600.0) { $stalls600++ }
                if ($ret -eq [IntPtr]::Zero) {
                    $probeErrors++
                }
            } catch {
                $iterSw.Stop()
                $probeErrors++
                $ms = [Math]::Round($iterSw.Elapsed.TotalMilliseconds, 2)
                $samples.Add($ms)
                if ($ms -gt 350.0) { $stalls350++ }
                if ($ms -ge 600.0) { $stalls600++ }
            }

            $remainingSleep = $IntervalMs - [int]$iterSw.ElapsedMilliseconds
            if ($remainingSleep -gt 0) {
                Start-Sleep -Milliseconds $remainingSleep
            }
        }
        $totalSw.Stop()

        # Re-check process liveness after loop
        if (-not (Get-Process -Id $TargetPid -ErrorAction SilentlyContinue)) {
            $processAlive = $false
        }

        $sorted = @($samples | Sort-Object)
        $count = $sorted.Count
        $minMs = if ($count -gt 0) { $sorted[0] } else { 0.0 }
        $maxMs = if ($count -gt 0) { $sorted[$count - 1] } else { 0.0 }
        $medMs = if ($count -gt 0) { $sorted[[int][Math]::Floor($count / 2)] } else { 0.0 }
        $p95Idx = if ($count -gt 0) { [Math]::Min($count - 1, [int][Math]::Ceiling($count * 0.95) - 1) } else { 0 }
        $p95Ms = if ($count -gt 0) { $sorted[$p95Idx] } else { 0.0 }

        Emit-Result -Payload ([ordered]@{
            status = if ($processAlive -and $count -gt 0) { 'PASS' } else { 'FAIL' }
            action = 'probe-latency'
            pid = $TargetPid
            hwnd = $hwnd.ToInt64()
            window_title = $winTitle
            window_class = $winClass
            timestamp_utc = [DateTime]::UtcNow.ToString('o')
            duration_ms = [int]$totalSw.ElapsedMilliseconds
            interval_ms = $IntervalMs
            sample_count = $count
            samples_ms = $samples
            min_latency_ms = $minMs
            median_latency_ms = $medMs
            p95_latency_ms = $p95Ms
            max_latency_ms = $maxMs
            stalls_over_350ms = $stalls350
            stalls_over_600ms = $stalls600
            process_alive = $processAlive
            probe_errors = $probeErrors
        }) -ExitCode $(if ($processAlive -and $count -gt 0) { 0 } else { 1 })
    }

    'click-and-verify' {
        if (-not $AutomationId -and -not $AutomationIdSuffix -and -not $ElementName -and -not $NameContains) {
            Emit-Result -Payload ([ordered]@{
                status = 'FAIL'
                action = 'click-and-verify'
                pid = $TargetPid
                error = 'One of -AutomationId, -AutomationIdSuffix, -ElementName, or -NameContains must be specified'
            }) -ExitCode 1
        }

        $targetEl = Find-ChildElement -Root $window -AutoId $AutomationId -AutoIdSuffix $AutomationIdSuffix -Name $ElementName -SubName $NameContains
        if (-not $targetEl) {
            Emit-Result -Payload ([ordered]@{
                status = 'FAIL'
                action = 'click-and-verify'
                pid = $TargetPid
                error = "Element not found (AutomationId='$AutomationId', Suffix='$AutomationIdSuffix', Name='$ElementName', NameContains='$NameContains')"
            }) -ExitCode 1
        }

        $verifyElBefore = if ($VerifyAutomationId -or $VerifyAutomationIdSuffix) {
            Find-ChildElement -Root $window -AutoId $VerifyAutomationId -AutoIdSuffix $VerifyAutomationIdSuffix -Name '' -SubName ''
        } else {
            $targetEl
        }

        $beforeState = [ordered]@{
            target_name = [string]$targetEl.Current.Name
            target_automation_id = [string]$targetEl.Current.AutomationId
            target_enabled = [bool]$targetEl.Current.IsEnabled
            target_offscreen = [bool]$targetEl.Current.IsOffscreen
            verify_text = Get-ElementTextValue -El $verifyElBefore
        }

        $beforeShot = $null
        if ($OutDir) {
            $beforeShot = Capture-WindowScreenshot -Hwnd $hwnd -FilePath (Join-Path $OutDir ("{0}_before.png" -f $ScreenshotPrefix))
        }

        # Invoke via UI Automation InvokePattern (accessibility action)
        $invokePattern = $null
        if (-not $targetEl.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern, [ref]$invokePattern)) {
            Emit-Result -Payload ([ordered]@{
                status = 'FAIL'
                action = 'click-and-verify'
                pid = $TargetPid
                error = "Element '$($targetEl.Current.AutomationId)' does not support InvokePattern"
            }) -ExitCode 1
        }

        $invokeSw = [System.Diagnostics.Stopwatch]::StartNew()
        $invoked = $false
        $invokeErr = ''
        try {
            $invokePattern.Invoke()
            $invoked = $true
        } catch {
            $invokeErr = $_.Exception.Message
        }
        if (-not $invoked) {
            $ctrlHwnd = [IntPtr]$targetEl.Current.NativeWindowHandle
            if ($ctrlHwnd -ne [IntPtr]::Zero) {
                $posted = [W7Win32Native]::PostMessage($ctrlHwnd, [W7Win32Native]::BM_CLICK, [UIntPtr]::Zero, [IntPtr]::Zero)
                if ($posted) { $invoked = $true }
            }
        }
        if (-not $invoked) {
            throw "Invoke failed ($invokeErr)"
        }
        $invokeSw.Stop()

        # Wait for expected state change with timeout
        $verified = $false
        $waitSw = [System.Diagnostics.Stopwatch]::StartNew()
        $afterVerifyText = ''
        if ($ExpectedTextContains) {
            while ($waitSw.ElapsedMilliseconds -lt $TimeoutMs) {
                $verifyElAfter = if ($VerifyAutomationId -or $VerifyAutomationIdSuffix) {
                    Find-ChildElement -Root $window -AutoId $VerifyAutomationId -AutoIdSuffix $VerifyAutomationIdSuffix -Name '' -SubName ''
                } else {
                    Find-ChildElement -Root $window -AutoId $AutomationId -AutoIdSuffix $AutomationIdSuffix -Name $ElementName -SubName $NameContains
                }
                $afterVerifyText = Get-ElementTextValue -El $verifyElAfter
                if ($afterVerifyText -and $afterVerifyText.Contains($ExpectedTextContains)) {
                    $verified = $true
                    break
                }
                Start-Sleep -Milliseconds 50
            }
        } else {
            Start-Sleep -Milliseconds 120
            $verifyElAfter = if ($VerifyAutomationId -or $VerifyAutomationIdSuffix) {
                Find-ChildElement -Root $window -AutoId $VerifyAutomationId -AutoIdSuffix $VerifyAutomationIdSuffix -Name '' -SubName ''
            } else {
                Find-ChildElement -Root $window -AutoId $AutomationId -AutoIdSuffix $AutomationIdSuffix -Name $ElementName -SubName $NameContains
            }
            $afterVerifyText = Get-ElementTextValue -El $verifyElAfter
            $verified = $true
        }
        $waitSw.Stop()

        $targetElAfter = Find-ChildElement -Root $window -AutoId $AutomationId -AutoIdSuffix $AutomationIdSuffix -Name $ElementName -SubName $NameContains
        $afterState = [ordered]@{
            target_name = if ($targetElAfter) { [string]$targetElAfter.Current.Name } else { '' }
            target_automation_id = if ($targetElAfter) { [string]$targetElAfter.Current.AutomationId } else { '' }
            target_enabled = if ($targetElAfter) { [bool]$targetElAfter.Current.IsEnabled } else { $false }
            target_offscreen = if ($targetElAfter) { [bool]$targetElAfter.Current.IsOffscreen } else { $true }
            verify_text = $afterVerifyText
        }

        $afterShot = $null
        if ($OutDir) {
            $afterShot = Capture-WindowScreenshot -Hwnd $hwnd -FilePath (Join-Path $OutDir ("{0}_after.png" -f $ScreenshotPrefix))
        }

        $stateChanged = ($beforeState.verify_text -ne $afterState.verify_text) -or ($beforeState.target_name -ne $afterState.target_name)
        $status = if ($verified) { 'PASS' } else { 'FAIL' }

        Emit-Result -Payload ([ordered]@{
            status = $status
            action = 'click-and-verify'
            pid = $TargetPid
            hwnd = $hwnd.ToInt64()
            window_title = $winTitle
            window_class = $winClass
            timestamp_utc = [DateTime]::UtcNow.ToString('o')
            automation_id = $AutomationId
            automation_id_suffix = $AutomationIdSuffix
            element_name = $ElementName
            name_contains = $NameContains
            verify_automation_id = $VerifyAutomationId
            verify_automation_id_suffix = $VerifyAutomationIdSuffix
            expected_text_contains = $ExpectedTextContains
            invoke_duration_ms = [Math]::Round($invokeSw.Elapsed.TotalMilliseconds, 2)
            verify_wait_ms = [int]$waitSw.ElapsedMilliseconds
            before = $beforeState
            after = $afterState
            state_changed = $stateChanged
            verified = $verified
            before_screenshot = $beforeShot
            after_screenshot = $afterShot
        }) -ExitCode $(if ($verified) { 0 } else { 1 })
    }

    'send-chat' {
        $inputEl = Find-ChildElement -Root $window -AutoId $AutomationId -AutoIdSuffix $AutomationIdSuffix -Name $ElementName -SubName $NameContains
        if (-not $inputEl) {
            Emit-Result -Payload ([ordered]@{
                status = 'FAIL'
                action = 'send-chat'
                pid = $TargetPid
                error = "Input element not found (suffix='$AutomationIdSuffix')"
                timestamp_utc = [DateTime]::UtcNow.ToString('o')
            }) -ExitCode 1
        }

        [void][W7Win32Native]::ShowWindow($hwnd, 9)
        [void][W7Win32Native]::SetForegroundWindow($hwnd)
        Start-Sleep -Milliseconds 120

        # Click inside the input box center using real mouse/focus, then confirm foreground PID
        $rect = $inputEl.Current.BoundingRectangle
        if (-not [double]::IsInfinity($rect.X) -and $rect.Width -gt 4 -and $rect.Height -gt 4) {
            $cx = [int]($rect.X + $rect.Width / 2)
            $cy = [int]($rect.Y + $rect.Height / 2)
            [System.Windows.Forms.Cursor]::Position = New-Object System.Drawing.Point($cx, $cy)
            [void][W7Win32Native]::PostMessage($hwnd, 0x0000, [UIntPtr]::Zero, [IntPtr]::Zero)
            try { $inputEl.SetFocus() } catch {}
        } else {
            try { $inputEl.SetFocus() } catch {}
        }
        Start-Sleep -Milliseconds 100

        $typedOk = $false
        $method = 'sendkeys'
        # Guard: only emit keyboard input when the exact TargetPid owns the foreground window
        $fgHwnd = [W7Win32Native]::GetForegroundWindow()
        $fgPid = [uint32]0
        [void][W7Win32Native]::GetWindowThreadProcessId($fgHwnd, [ref]$fgPid)
        if ($fgPid -ne [uint32]$TargetPid) {
            [void][W7Win32Native]::SetForegroundWindow($hwnd)
            Start-Sleep -Milliseconds 150
            try { $inputEl.SetFocus() } catch {}
            $fgHwnd = [W7Win32Native]::GetForegroundWindow()
            $fgPid = [uint32]0
            [void][W7Win32Native]::GetWindowThreadProcessId($fgHwnd, [ref]$fgPid)
        }

        # Try UIA ValuePattern first (does not steal clipboard or depend on keyboard layout)
        $vpObj = $null
        if ($inputEl.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$vpObj)) {
            try {
                $vpObj.SetValue($InputText)
                $typedOk = $true
                $method = 'value_pattern'
            } catch {}
        }
        if (-not $typedOk) {
            if ($fgPid -ne [uint32]$TargetPid) {
                Emit-Result -Payload ([ordered]@{
                    status = 'FAIL'
                    action = 'send-chat'
                    pid = $TargetPid
                    error = "Foreground window belongs to PID $fgPid, refusing to send keys"
                    timestamp_utc = [DateTime]::UtcNow.ToString('o')
                }) -ExitCode 1
            }
            [System.Windows.Forms.Clipboard]::SetText($InputText)
            Start-Sleep -Milliseconds 40
            [System.Windows.Forms.SendKeys]::SendWait('^v')
            Start-Sleep -Milliseconds 80
            $typedOk = $true
            $method = 'clipboard_paste'
        }

        # Submit strictly via UIA InvokePattern on ASCII AutomationIdSuffix 'aiSendBtn' first
        # (100% immune to PS 5.1 UTF-8/CP1251 string issues and works even without foreground focus);
        # fall back to SendKeys Enter only if button not found and TargetPid owns foreground.
        $submitted = $false
        $sendBtn = Find-ChildElement -Root $window -AutoId '' -AutoIdSuffix 'aiSendBtn' -Name '' -SubName ''
        if ($sendBtn) {
            $invObj = $null
            if ($sendBtn.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern, [ref]$invObj)) {
                try {
                    $invObj.Invoke()
                    $submitted = $true
                } catch {}
            }
        }
        if (-not $submitted -and $fgPid -eq [uint32]$TargetPid) {
            [System.Windows.Forms.SendKeys]::SendWait('{ENTER}')
            $submitted = $true
        }

        $verified = $false
        $afterVerifyText = ''
        $waitSw = [System.Diagnostics.Stopwatch]::StartNew()
        if ($ExpectedTextContains -and ($VerifyAutomationId -or $VerifyAutomationIdSuffix)) {
            while ($waitSw.ElapsedMilliseconds -lt $WaitReplyMs) {
                $ve = Find-ChildElement -Root $window -AutoId $VerifyAutomationId -AutoIdSuffix $VerifyAutomationIdSuffix -Name '' -SubName ''
                if ($ve) {
                    $afterVerifyText = Get-ElementTextValue -El $ve
                    if ($afterVerifyText -and $afterVerifyText.Contains($ExpectedTextContains)) {
                        $verified = $true
                        break
                    }
                }
                Start-Sleep -Milliseconds 150
            }
        } else {
            Start-Sleep -Milliseconds 400
            $verified = $typedOk
        }
        $waitSw.Stop()

        $afterShot = $null
        if ($OutDir) {
            $afterShot = Capture-WindowScreenshot -Hwnd $hwnd -FilePath (Join-Path $OutDir ("{0}_after.png" -f $ScreenshotPrefix))
        }

        Emit-Result -Payload ([ordered]@{
            status = if ($verified) { 'PASS' } else { 'FAIL' }
            action = 'send-chat'
            pid = $TargetPid
            method = $method
            foreground_pid = [int]$fgPid
            typed_ok = $typedOk
            verified = $verified
            verify_wait_ms = [int]$waitSw.ElapsedMilliseconds
            expected_text_contains = $ExpectedTextContains
            verify_text_preview = if ($afterVerifyText.Length -gt 400) { $afterVerifyText.Substring($afterVerifyText.Length - 400) } else { $afterVerifyText }
            after_screenshot = $afterShot
            timestamp_utc = [DateTime]::UtcNow.ToString('o')
        }) -ExitCode $(if ($verified) { 0 } else { 1 })
    }

    'send-hotkey' {
        [void][W7Win32Native]::ShowWindow($hwnd, 9)
        [void][W7Win32Native]::SetForegroundWindow($hwnd)
        Start-Sleep -Milliseconds 120
        $fgHwnd = [W7Win32Native]::GetForegroundWindow()
        $fgPid = [uint32]0
        [void][W7Win32Native]::GetWindowThreadProcessId($fgHwnd, [ref]$fgPid)
        $sent = $false
        if ($fgPid -eq [uint32]$TargetPid -and $InputText) {
            [System.Windows.Forms.SendKeys]::SendWait($InputText)
            Start-Sleep -Milliseconds 250
            $sent = $true
        }
        $afterShot = $null
        if ($OutDir) {
            $afterShot = Capture-WindowScreenshot -Hwnd $hwnd -FilePath (Join-Path $OutDir ("{0}_after.png" -f $ScreenshotPrefix))
        }
        Emit-Result -Payload ([ordered]@{
            status = if ($sent) { 'PASS' } else { 'FAIL' }
            action = 'send-hotkey'
            pid = $TargetPid
            foreground_pid = [int]$fgPid
            keys = $InputText
            sent = $sent
            after_screenshot = $afterShot
            timestamp_utc = [DateTime]::UtcNow.ToString('o')
        }) -ExitCode $(if ($sent) { 0 } else { 1 })
    }
}
