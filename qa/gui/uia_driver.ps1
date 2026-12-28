# W7-2: External Windows UI Automation Driver
# Uses .NET UIAutomationClient / UIAutomationTypes / System.Windows.Forms / System.Drawing.
# Strictly targets ONLY the exact -TargetPid process; never interacts with unrelated windows.

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('inspect', 'probe-latency', 'click-and-verify')]
    [string]$Action,

    [Parameter(Mandatory = $true)]
    [int]$TargetPid,

    [int]$TimeoutMs = 15000,
    [string]$OutDir = '',
    [string]$JsonOut = '',

    # probe-latency parameters
    [int]$DurationMs = 2000,
    [int]$IntervalMs = 50,

    # click-and-verify parameters
    [string]$AutomationId = '',
    [string]$ElementName = '',
    [string]$VerifyAutomationId = '',
    [string]$ExpectedTextContains = '',
    [string]$ScreenshotPrefix = 'action'
)

$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

public static class W7Win32Native {
    public const uint WM_NULL = 0x0000;
    public const uint BM_CLICK = 0x00F5;
    public const uint SMTO_BLOCK = 0x0001;
    public const uint SMTO_ABORTIFHUNG = 0x0002;
    public const uint PW_RENDERFULLCONTENT = 0x00000002;

    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Auto)]
    public static extern bool PostMessage(IntPtr hWnd, uint Msg, UIntPtr wParam, IntPtr lParam);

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
    public static extern uint GetDpiForWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern uint GetDpiForSystem();

    [DllImport("user32.dll")]
    public static extern bool SetProcessDpiAwarenessContext(IntPtr dpiContext);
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

function Find-TargetWindow {
    param([int]$PidToFind, [int]$WaitTimeoutMs)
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
        if ($wins -and $wins.Count -gt 0) {
            for ($i = 0; $i -lt $wins.Count; $i++) {
                $w = $wins.Item($i)
                try {
                    $hwnd = $w.Current.NativeWindowHandle
                    $rect = $w.Current.BoundingRectangle
                    if ($hwnd -ne 0 -and -not [double]::IsInfinity($rect.Width) -and $rect.Width -gt 50 -and $rect.Height -gt 50) {
                        return $w
                    }
                } catch {
                    # Window may still be initializing
                }
            }
        }
        Start-Sleep -Milliseconds 100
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
        return [string]$El.Current.Name
    } catch {
        return ''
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

    $bmp = New-Object System.Drawing.Bitmap($w, $h, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    try {
        $gfx = [System.Drawing.Graphics]::FromImage($bmp)
        try {
            $hdc = $gfx.GetHdc()
            try {
                $printed = [W7Win32Native]::PrintWindow($Hwnd, $hdc, [W7Win32Native]::PW_RENDERFULLCONTENT)
                if (-not $printed) {
                    $printed = [W7Win32Native]::PrintWindow($Hwnd, $hdc, 0)
                }
            } finally {
                $gfx.ReleaseHdc($hdc)
            }
            if (-not $printed) {
                $gfx.CopyFromScreen($rect.Left, $rect.Top, 0, 0, (New-Object System.Drawing.Size($w, $h)))
            }
        } finally {
            $gfx.Dispose()
        }
        $bmp.Save($FilePath, [System.Drawing.Imaging.ImageFormat]::Png)
    } finally {
        $bmp.Dispose()
    }
    return [ordered]@{
        path = $FilePath
        width = $w
        height = $h
        bytes = (Get-Item -LiteralPath $FilePath).Length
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

function Find-ChildElement {
    param(
        [System.Windows.Automation.AutomationElement]$Root,
        [string]$AutoId,
        [string]$Name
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
    return $null
}

# Locate target window strictly by exact PID
$window = Find-TargetWindow -PidToFind $TargetPid -WaitTimeoutMs $TimeoutMs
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
$displayInfo = Get-DisplayAndDpiInfo -Hwnd $hwnd

switch ($Action) {
    'inspect' {
        $elements = New-Object 'System.Collections.Generic.List[object]'
        $all = $window.FindAll(
            [System.Windows.Automation.TreeScope]::Subtree,
            [System.Windows.Automation.Condition]::TrueCondition
        )
        $maxNodes = [Math]::Min($all.Count, 500)
        for ($i = 0; $i -lt $maxNodes; $i++) {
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
                    IsEnabled = [bool]$el.Current.IsEnabled
                    IsOffscreen = [bool]$el.Current.IsOffscreen
                    BoundingRectangle = (Get-ElementRectObj -Rect $el.Current.BoundingRectangle)
                })
            } catch {
                # Skip transient element
            }
        }

        $shotInfo = $null
        if ($OutDir) {
            $shotPath = Join-Path $OutDir ("inspect_pid_{0}.png" -f $TargetPid)
            $shotInfo = Capture-WindowScreenshot -Hwnd $hwnd -FilePath $shotPath
        }

        Emit-Result -Payload ([ordered]@{
            status = 'PASS'
            action = 'inspect'
            pid = $TargetPid
            hwnd = $hwnd.ToInt64()
            window_title = $winTitle
            timestamp_utc = [DateTime]::UtcNow.ToString('o')
            screen = $displayInfo.screen
            dpi = $displayInfo.dpi
            screenshot = $shotInfo
            element_count = $elements.Count
            truncated = ($all.Count -gt $maxNodes)
            elements = $elements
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
        if (-not $AutomationId -and -not $ElementName) {
            Emit-Result -Payload ([ordered]@{
                status = 'FAIL'
                action = 'click-and-verify'
                pid = $TargetPid
                error = 'Either -AutomationId or -ElementName must be specified'
            }) -ExitCode 1
        }

        $targetEl = Find-ChildElement -Root $window -AutoId $AutomationId -Name $ElementName
        if (-not $targetEl) {
            Emit-Result -Payload ([ordered]@{
                status = 'FAIL'
                action = 'click-and-verify'
                pid = $TargetPid
                error = "Element not found (AutomationId='$AutomationId', Name='$ElementName')"
            }) -ExitCode 1
        }

        $verifyElBefore = if ($VerifyAutomationId) {
            Find-ChildElement -Root $window -AutoId $VerifyAutomationId -Name ''
        } else {
            $targetEl
        }

        $beforeState = [ordered]@{
            target_name = [string]$targetEl.Current.Name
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
        for ($attempt = 0; $attempt -lt 3; $attempt++) {
            try {
                try { $targetEl.SetFocus() } catch {}
                $invokePattern.Invoke()
                $invoked = $true
                break
            } catch {
                $invokeErr = $_.Exception.Message
                Start-Sleep -Milliseconds 100
            }
        }
        if (-not $invoked) {
            $ctrlHwnd = [IntPtr]$targetEl.Current.NativeWindowHandle
            if ($ctrlHwnd -ne [IntPtr]::Zero) {
                $posted = [W7Win32Native]::PostMessage($ctrlHwnd, [W7Win32Native]::BM_CLICK, [UIntPtr]::Zero, [IntPtr]::Zero)
                if ($posted) { $invoked = $true }
            }
        }
        if (-not $invoked) {
            throw "Invoke failed after retries ($invokeErr)"
        }
        $invokeSw.Stop()

        # Wait for expected state change with timeout
        $verified = $false
        $waitSw = [System.Diagnostics.Stopwatch]::StartNew()
        $afterVerifyText = ''
        if ($ExpectedTextContains) {
            while ($waitSw.ElapsedMilliseconds -lt $TimeoutMs) {
                $verifyElAfter = if ($VerifyAutomationId) {
                    Find-ChildElement -Root $window -AutoId $VerifyAutomationId -Name ''
                } else {
                    Find-ChildElement -Root $window -AutoId $AutomationId -Name $ElementName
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
            $verifyElAfter = if ($VerifyAutomationId) {
                Find-ChildElement -Root $window -AutoId $VerifyAutomationId -Name ''
            } else {
                Find-ChildElement -Root $window -AutoId $AutomationId -Name $ElementName
            }
            $afterVerifyText = Get-ElementTextValue -El $verifyElAfter
            $verified = $true
        }
        $waitSw.Stop()

        $targetElAfter = Find-ChildElement -Root $window -AutoId $AutomationId -Name $ElementName
        $afterState = [ordered]@{
            target_name = if ($targetElAfter) { [string]$targetElAfter.Current.Name } else { '' }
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
            timestamp_utc = [DateTime]::UtcNow.ToString('o')
            automation_id = $AutomationId
            element_name = $ElementName
            verify_automation_id = $VerifyAutomationId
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
}
