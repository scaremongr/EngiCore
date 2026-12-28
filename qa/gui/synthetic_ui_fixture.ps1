# W7-2: Synthetic WinForms UI Fixture for PQA-02 & PQA-03 external GUI verification
# Emulates Preview pane hide/restore (PQA-03), chat input, and a deterministic 700ms UI thread stall (PQA-02 sensitivity).

[CmdletBinding()]
param(
    [string]$Title = 'EngiCore Synthetic PQA Fixture',
    [int]$StallMs = 700,
    [string]$ReadyFile = ''
)

$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

[System.Windows.Forms.Application]::EnableVisualStyles()

$form = New-Object System.Windows.Forms.Form
$form.Name = 'frmSyntheticPqa'
$form.Text = $Title
$form.Size = New-Object System.Drawing.Size(860, 540)
$form.MinimumSize = New-Object System.Drawing.Size(640, 420)
$form.StartPosition = [System.Windows.Forms.FormStartPosition]::CenterScreen

# Top toolbar panel
$topPanel = New-Object System.Windows.Forms.Panel
$topPanel.Name = 'pnlToolbar'
$topPanel.Dock = [System.Windows.Forms.DockStyle]::Top
$topPanel.Height = 52
$topPanel.BackColor = [System.Drawing.Color]::FromArgb(240, 244, 248)

$btnTogglePreview = New-Object System.Windows.Forms.Button
$btnTogglePreview.Name = 'btnTogglePreview'
$btnTogglePreview.Text = 'Hide Preview'
$btnTogglePreview.Location = New-Object System.Drawing.Point(12, 10)
$btnTogglePreview.Size = New-Object System.Drawing.Size(150, 32)
$btnTogglePreview.TabIndex = 0

$lblPreviewState = New-Object System.Windows.Forms.Label
$lblPreviewState.Name = 'lblPreviewState'
$lblPreviewState.Text = 'Preview: Visible'
$lblPreviewState.Location = New-Object System.Drawing.Point(176, 16)
$lblPreviewState.Size = New-Object System.Drawing.Size(180, 24)

$btnTriggerStall = New-Object System.Windows.Forms.Button
$btnTriggerStall.Name = 'btnTriggerStall'
$btnTriggerStall.Text = "Trigger Stall (${StallMs}ms)"
$btnTriggerStall.Location = New-Object System.Drawing.Point(370, 10)
$btnTriggerStall.Size = New-Object System.Drawing.Size(180, 32)
$btnTriggerStall.TabIndex = 1

$lblStallStatus = New-Object System.Windows.Forms.Label
$lblStallStatus.Name = 'lblStallStatus'
$lblStallStatus.Text = 'Stalls: 0'
$lblStallStatus.Location = New-Object System.Drawing.Point(565, 16)
$lblStallStatus.Size = New-Object System.Drawing.Size(260, 24)

$topPanel.Controls.AddRange(@($btnTogglePreview, $lblPreviewState, $btnTriggerStall, $lblStallStatus))

# Preview pane (right side)
$previewPanel = New-Object System.Windows.Forms.Panel
$previewPanel.Name = 'pnlPreviewPane'
$previewPanel.Dock = [System.Windows.Forms.DockStyle]::Right
$previewPanel.Width = 340
$previewPanel.BackColor = [System.Drawing.Color]::FromArgb(228, 236, 244)
$previewPanel.BorderStyle = [System.Windows.Forms.BorderStyle]::FixedSingle

$lblPreviewCanvas = New-Object System.Windows.Forms.Label
$lblPreviewCanvas.Name = 'lblPreviewCanvas'
$lblPreviewCanvas.Text = 'Preview Canvas: synthetic_plan_rev1.dwg'
$lblPreviewCanvas.Location = New-Object System.Drawing.Point(14, 18)
$lblPreviewCanvas.Size = New-Object System.Drawing.Size(310, 48)
$previewPanel.Controls.Add($lblPreviewCanvas)

# Chat area (left/fill)
$chatPanel = New-Object System.Windows.Forms.Panel
$chatPanel.Name = 'pnlChatArea'
$chatPanel.Dock = [System.Windows.Forms.DockStyle]::Fill
$chatPanel.Padding = New-Object System.Windows.Forms.Padding(12)

$txtChatHistory = New-Object System.Windows.Forms.TextBox
$txtChatHistory.Name = 'txtChatHistory'
$txtChatHistory.Multiline = $true
$txtChatHistory.ReadOnly = $true
$txtChatHistory.Dock = [System.Windows.Forms.DockStyle]::Fill
$txtChatHistory.Text = "System: Synthetic PQA fixture ready.`r`nActive file: synthetic_plan_rev1.dwg"

$txtChatInput = New-Object System.Windows.Forms.TextBox
$txtChatInput.Name = 'txtChatInput'
$txtChatInput.Dock = [System.Windows.Forms.DockStyle]::Bottom
$txtChatInput.Height = 36
$txtChatInput.Text = ''
$txtChatInput.TabIndex = 2

$chatPanel.Controls.Add($txtChatHistory)
$chatPanel.Controls.Add($txtChatInput)

$form.Controls.Add($chatPanel)
$form.Controls.Add($previewPanel)
$form.Controls.Add($topPanel)

# Event handlers
$script:stallCount = 0

$btnTogglePreview.Add_Click({
    if ($previewPanel.Visible) {
        $previewPanel.Visible = $false
        $btnTogglePreview.Text = 'Restore Preview'
        $lblPreviewState.Text = 'Preview: Hidden'
    } else {
        $previewPanel.Visible = $true
        $btnTogglePreview.Text = 'Hide Preview'
        $lblPreviewState.Text = 'Preview: Visible'
    }
})

$btnTriggerStall.Add_Click({
    $script:stallCount++
    # Intentionally block the WinForms UI thread to verify external stall detector sensitivity (PQA-02)
    [System.Threading.Thread]::Sleep($StallMs)
    $lblStallStatus.Text = "Stalls: $($script:stallCount) (last ${StallMs}ms)"
})

$form.Add_Shown({
    $form.Activate()
    if ($ReadyFile) {
        $readyPayload = [ordered]@{
            pid = $PID
            hwnd = $form.Handle.ToInt64()
            title = $form.Text
            ready_utc = [DateTime]::UtcNow.ToString('o')
        }
        $readyPayload | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $ReadyFile -Encoding UTF8
    }
})

[void][System.Windows.Forms.Application]::Run($form)
