Add-Type -AssemblyName System.Windows.Forms, System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class AetherControlPageNative {
    [DllImport("kernel32.dll")] public static extern IntPtr GetConsoleWindow();
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
}
'@
$console = [AetherControlPageNative]::GetConsoleWindow()
if ($console -ne [IntPtr]::Zero) { [void][AetherControlPageNative]::ShowWindow($console, 0) }

$dark = [System.Drawing.Color]::FromArgb(24, 26, 32)
$panel = [System.Drawing.Color]::FromArgb(36, 39, 48)
$white = [System.Drawing.Color]::FromArgb(242, 244, 247)
$muted = [System.Drawing.Color]::FromArgb(177, 183, 193)
$orange = [System.Drawing.Color]::FromArgb(255, 140, 0)
$cyan = [System.Drawing.Color]::FromArgb(90, 205, 220)

$form = New-Object System.Windows.Forms.Form
$form.Text = 'AETHER AR - Help'
$form.StartPosition = 'CenterScreen'
$form.ClientSize = New-Object System.Drawing.Size(1016, 690)
$form.FormBorderStyle = 'FixedDialog'
$form.MaximizeBox = $false
$form.MinimizeBox = $false
$form.BackColor = $dark
$form.ForeColor = $white
$form.Font = New-Object System.Drawing.Font('Segoe UI', 9)

function Add-Label($parent, $text, $x, $y, $w, $h, $size, $bold, $color) {
    $label = New-Object System.Windows.Forms.Label
    $label.Text = $text
    $label.Location = New-Object System.Drawing.Point($x, $y)
    $label.Size = New-Object System.Drawing.Size($w, $h)
    $label.Font = New-Object System.Drawing.Font('Segoe UI', $size, $(if ($bold) { [System.Drawing.FontStyle]::Bold } else { [System.Drawing.FontStyle]::Regular }))
    $label.ForeColor = $color
    $parent.Controls.Add($label)
    return $label
}

function Draw-Button($graphics, $x, $y, $text, $accent) {
    $fill = New-Object System.Drawing.SolidBrush($panel)
    $edge = New-Object System.Drawing.Pen($accent, 2)
    $font = New-Object System.Drawing.Font('Segoe UI', 8, [System.Drawing.FontStyle]::Bold)
    $sf = New-Object System.Drawing.StringFormat
    $sf.Alignment = [System.Drawing.StringAlignment]::Center
    $sf.LineAlignment = [System.Drawing.StringAlignment]::Center
    $graphics.FillEllipse($fill, $x - 13, $y - 13, 26, 26)
    $graphics.DrawEllipse($edge, $x - 13, $y - 13, 26, 26)
    $graphics.DrawString($text, $font, [System.Drawing.Brushes]::White, [System.Drawing.RectangleF]::new($x - 13, $y - 13, 26, 26), $sf)
    $sf.Dispose(); $font.Dispose(); $edge.Dispose(); $fill.Dispose()
}

function Draw-PSButton($graphics, $symbol) {
    $graphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $color = switch ($symbol) {
        'Cross' { [System.Drawing.Color]::FromArgb(75, 153, 255); break }
        'Circle' { [System.Drawing.Color]::FromArgb(239, 83, 94); break }
        'Square' { [System.Drawing.Color]::FromArgb(225, 108, 184); break }
        'Triangle' { [System.Drawing.Color]::FromArgb(91, 202, 133); break }
        default { $white }
    }
    $pen = New-Object System.Drawing.Pen($color, 2.5)
    switch ($symbol) {
        'Cross' {
            $graphics.DrawLine($pen, 5, 5, 21, 21)
            $graphics.DrawLine($pen, 21, 5, 5, 21)
        }
        'Circle' { $graphics.DrawEllipse($pen, 4, 4, 18, 18) }
        'Square' { $graphics.DrawRectangle($pen, 5, 5, 16, 16) }
        'Triangle' {
            $points = [System.Drawing.Point[]]@(
                [System.Drawing.Point]::new(13, 3),
                [System.Drawing.Point]::new(23, 21),
                [System.Drawing.Point]::new(3, 21))
            $graphics.DrawPolygon($pen, $points)
        }
    }
    $pen.Dispose()
}

function Draw-Controller($graphics, $side) {
    $graphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $shell = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(68, 73, 83))
    $edge = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(164, 171, 182), 2.5)
    $inner = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(105, 112, 124), 1.5)
    $accent = if ($side -eq 'Left') { $orange } else { $cyan }
    $accentBrush = New-Object System.Drawing.SolidBrush($accent)
    $labelFont = New-Object System.Drawing.Font('Segoe UI', 8, [System.Drawing.FontStyle]::Bold)

    if ($side -eq 'Left') {
        $grip = [System.Drawing.Point[]]@(
            [System.Drawing.Point]::new(53, 128), [System.Drawing.Point]::new(112, 124),
            [System.Drawing.Point]::new(126, 214), [System.Drawing.Point]::new(106, 252),
            [System.Drawing.Point]::new(72, 247), [System.Drawing.Point]::new(48, 177))
    } else {
        $grip = [System.Drawing.Point[]]@(
            [System.Drawing.Point]::new(58, 124), [System.Drawing.Point]::new(117, 128),
            [System.Drawing.Point]::new(122, 177), [System.Drawing.Point]::new(98, 247),
            [System.Drawing.Point]::new(64, 252), [System.Drawing.Point]::new(44, 214))
    }
    $graphics.FillPolygon($shell, $grip)
    $graphics.DrawPolygon($edge, $grip)
    $graphics.FillEllipse($shell, 31, 35, 116, 112)
    $graphics.DrawEllipse($edge, 31, 35, 116, 112)
    $graphics.DrawEllipse($inner, 40, 44, 98, 94)

    if ($side -eq 'Left') {
        $stickX = 62; $faceX = 114
        Draw-Button $graphics $faceX 76 'X' $accent
        Draw-Button $graphics $faceX 112 'Y' $accent
        $graphics.FillRectangle($accentBrush, 45, 154, 42, 17)
        $graphics.DrawString('MENU', $labelFont, [System.Drawing.Brushes]::Black, 48, 155)
        $graphics.DrawString('L1', $labelFont, $accentBrush, 112, 22)
        $graphics.DrawString('L2', $labelFont, $accentBrush, 108, 193)
    } else {
        $stickX = 116; $faceX = 64
        Draw-Button $graphics $faceX 76 'A' $accent
        Draw-Button $graphics $faceX 112 'B' $accent
        $graphics.DrawString('R1', $labelFont, $accentBrush, 111, 22)
        $graphics.DrawString('R2', $labelFont, $accentBrush, 108, 193)
    }
    $stickFill = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(32, 35, 41))
    $graphics.FillEllipse($stickFill, $stickX - 14, 82, 30, 30)
    $graphics.DrawEllipse($inner, $stickX - 14, 82, 30, 30)
    $graphics.FillEllipse($accentBrush, $stickX - 4, 92, 10, 10)
    $graphics.DrawString('STICK', $labelFont, [System.Drawing.Brushes]::White, 55, 266)

    $labelFont.Dispose(); $stickFill.Dispose(); $accentBrush.Dispose(); $inner.Dispose(); $edge.Dispose(); $shell.Dispose()
}

function Add-ControlRow($parent, $y, $key, $description, $accent, $psSymbol = '') {
    $badge = New-Object System.Windows.Forms.Panel
    $badge.Location = New-Object System.Drawing.Point(0, $y)
    $badge.Size = New-Object System.Drawing.Size(68, 30)
    $badge.BackColor = $dark
    $parent.Controls.Add($badge)
    $keyLabel = Add-Label $badge $key 0 0 68 30 8 $true $accent
    $keyLabel.TextAlign = [System.Drawing.ContentAlignment]::MiddleCenter
    $textX = 78; $textWidth = 218
    if ($psSymbol) {
        Add-Label $parent '>' 70 ($y + 4) 14 22 9 $true $muted | Out-Null
        $icon = New-Object System.Windows.Forms.PictureBox
        $icon.Location = New-Object System.Drawing.Point(88, ($y + 3))
        $icon.Size = New-Object System.Drawing.Size(26, 26)
        $icon.BackColor = $panel
        $icon.Tag = $psSymbol
        $icon.Add_Paint({ param($sender, $eventArgs) Draw-PSButton $eventArgs.Graphics ([string]$sender.Tag) })
        $parent.Controls.Add($icon)
        $textX = 120; $textWidth = 176
    }
    $text = Add-Label $parent $description $textX ($y + 1) $textWidth 34 8.5 $false $white
    $text.AutoEllipsis = $false
}

$header = New-Object System.Windows.Forms.Panel
$header.Location = New-Object System.Drawing.Point(0, 0)
$header.Size = New-Object System.Drawing.Size(1000, 82)
$header.BackColor = $dark
$form.Controls.Add($header)
Add-Label $header 'CONTROLLER GUIDE' 24 12 400 34 21 $true $orange | Out-Null
Add-Label $header 'Quest controls mapped to Budokai Tenkaichi 3 (PS2)' 26 48 600 22 10 $false $muted | Out-Null

function New-ControllerColumn($x, $side, $title, $accent, $rows) {
    $column = New-Object System.Windows.Forms.Panel
    $column.Location = New-Object System.Drawing.Point($x, 94)
    $column.Size = New-Object System.Drawing.Size(466, 388)
    $column.BackColor = $panel
    $form.Controls.Add($column)
    Add-Label $column $title 16 12 220 24 11 $true $accent | Out-Null

    $art = New-Object System.Windows.Forms.PictureBox
    $art.Location = New-Object System.Drawing.Point(12, 48)
    $art.Size = New-Object System.Drawing.Size(158, 292)
    $art.BackColor = $panel
    $art.Tag = $side
    $art.Add_Paint({ param($sender, $eventArgs) Draw-Controller $eventArgs.Graphics ([string]$sender.Tag) })
    $column.Controls.Add($art)

    $map = New-Object System.Windows.Forms.Panel
    $map.Location = New-Object System.Drawing.Point(178, 48)
    $map.Size = New-Object System.Drawing.Size(276, 292)
    $map.BackColor = $panel
    $column.Controls.Add($map)
    for ($i = 0; $i -lt $rows.Count; $i++) {
        $symbol = if ($rows[$i].Count -gt 2) { $rows[$i][2] } else { '' }
        Add-ControlRow $map ($i * 40) $rows[$i][0] $rows[$i][1] $accent $symbol
    }
    return $column
}

$leftRows = @(
    @('LEFT STICK', 'Left analog; D-pad in menus'),
    @('L3', 'Click left stick'),
    @('X', 'Square action in combat', 'Square'),
    @('Y', 'Triangle action in combat', 'Triangle'),
    @('L1', 'Trigger; place when ray is visible'),
    @('L2', 'Grip input'),
    @('MENU', "START; pause`nHold 3 s for Space Setup")
)
$rightRows = @(
    @('R STICK', 'Right analog'),
    @('R3', 'Click right stick'),
    @('A', 'Confirm menus', 'Cross'),
    @('B', 'Back / cancel menus', 'Circle'),
    @('R1', 'Trigger; place when ray is visible'),
    @('R2', 'Grip input'),
    @('SELECT', 'Not mapped on Quest controllers')
)
$leftColumn = New-ControllerColumn 24 'Left' 'LEFT CONTROLLER' $orange $leftRows
$rightColumn = New-ControllerColumn 510 'Right' 'RIGHT CONTROLLER' $cyan $rightRows

Add-Label $form 'SPECIAL ACTIONS' 24 494 280 22 10 $true $orange | Out-Null
$special = New-Object System.Windows.Forms.Panel
$special.Location = New-Object System.Drawing.Point(24, 520)
$special.Size = New-Object System.Drawing.Size(952, 94)
$special.BackColor = $panel
$form.Controls.Add($special)
Add-Label $special 'Both stick clicks' 14 12 200 20 9 $true $white | Out-Null
Add-Label $special 'Choose the fight placement again' 14 38 270 36 9 $false $muted | Out-Null
Add-Label $special 'L2 + R2 + START' 324 12 220 20 9 $true $white | Out-Null
Add-Label $special 'Switch between Room and Screen mode' 324 38 285 36 9 $false $muted | Out-Null
Add-Label $special 'Triggers' 654 12 200 20 9 $true $white | Out-Null
Add-Label $special 'Place only while the pointer ray is visible; not for menu selection.' 654 38 280 42 8.5 $false $muted | Out-Null

Add-Label $form 'Combat actions vary by character. Ultimate: left grip + right stick down + Y.' 24 632 610 24 9 $false $muted | Out-Null
$recording = New-Object System.Windows.Forms.Button
$recording.Text = 'Quest recordings'
$recording.Location = New-Object System.Drawing.Point(662, 626)
$recording.Size = New-Object System.Drawing.Size(190, 36)
$recording.FlatStyle = 'Flat'
$recording.BackColor = $panel
$recording.ForeColor = $white
$recording.FlatAppearance.BorderColor = $cyan
$recording.Add_Click({
    [void][System.Windows.Forms.MessageBox]::Show($form,
        "Use Air Link for the Quest's built-in camera recording.`n`nStart recording in Quest Home, then connect through Air Link and start AETHER AR. This was confirmed working on the test Quest 3; your PC and Wi-Fi can affect performance.`n`nKnown issue: recording over USB Link can cause severe lag or freezing, even in the Link menu without AETHER AR. Dark trails behind fighters have also been reported. USB recording is not fixed or validated in this release.`n`nThe camera menu and recording shortcut may be unavailable inside Link. Leave Link to stop recording in Quest Home. Do not use the power button as a recording fix.",
        'AETHER AR - Quest recordings', 'OK', 'Information')
})
$form.Controls.Add($recording)
$close = New-Object System.Windows.Forms.Button
$close.Text = 'Close'
$close.Location = New-Object System.Drawing.Point(864, 626)
$close.Size = New-Object System.Drawing.Size(112, 36)
$close.FlatStyle = 'Flat'
$close.BackColor = $panel
$close.ForeColor = $white
$close.FlatAppearance.BorderColor = $orange
$close.Add_Click({ $form.Close() })
$form.Controls.Add($close)

$tabs = New-Object System.Windows.Forms.TabControl
$tabs.Location = New-Object System.Drawing.Point(8, 8)
$tabs.Size = New-Object System.Drawing.Size(1000, 624)
$setupTab = New-Object System.Windows.Forms.TabPage
$setupTab.Text = 'Quest setup - Start here'
$setupTab.BackColor = $dark
$setupTab.Padding = New-Object System.Windows.Forms.Padding(16)
$guideTab = New-Object System.Windows.Forms.TabPage
$guideTab.Text = 'Controller guide'
$guideTab.BackColor = $dark
$tabs.TabPages.Add($setupTab)
$tabs.TabPages.Add($guideTab)
# The tab title replaces the old header; the existing controller layout stays intact below it.
foreach ($control in @($form.Controls)) {
    if ($control -eq $close -or $control -eq $header) { continue }
    $control.Top -= 82
    $guideTab.Controls.Add($control)
}
$form.Controls.Remove($header)
$header.Dispose()
$close.Location = New-Object System.Drawing.Point(888, 642)
$setupText = @'
1. ON YOUR QUEST: scan your own room
Open Settings > Physical space > Space setup. Include the floor, walls and desk/table.
Your room scan comes from YOUR headset. No room file needs to be downloaded or copied.

2. ON YOUR PC: open Meta Horizon Link
This is Meta's PC app, not the AETHER AR window. Install it from meta.com/quest/setup
if it is missing, then follow its instructions to pair your Quest with this PC.

3. ON YOUR PC: Meta Horizon Link > Settings > General
OpenXR Runtime: press "Set Meta Horizon Link as active" (or check it is already active).
Unknown sources: ON. AETHER AR is an unofficial app, not a Meta store app.

4. ON YOUR PC: Meta Horizon Link > Settings > Beta (or Developer)
Developer Runtime Features: ON. Enables the mixed-reality features below.
Passthrough over Meta Horizon Link: ON. Lets the headset show your real surroundings.
Spatial Data over Meta Horizon Link: ON. Lets AETHER AR read the walls, floor and furniture
from your Quest's room scan. This does NOT publish your room or copy somebody else's room.
These Meta permissions must be enabled manually; AETHER AR does not change them for you.
One other Link setting AETHER AR does turn on for you: the passthrough edge fix (no black
shadow behind the fighters). Link restarts once for it when you press Start; see the line
"Link passthrough edge fix" in the AETHER AR window.

5. CONNECT AND PLAY
On the Quest: Quick Settings > Link > Air Link, then connect to your PC.
On the PC: in AETHER AR choose Mode: Room and press Start. Menus: left stick + A; B = back.
If no room is found, run Space Setup again on the Quest, then reconnect and start again.

6. RECORDING ON QUEST
Start the Quest camera recording in Quest Home BEFORE connecting through Air Link.
USB Link with recording has a known lag/freezing issue, even without AETHER AR running.
If the camera controls do not work inside Link, leave Link to stop recording in Quest Home.

The PC's Developer Runtime Features switch is NOT the Quest's developer mode.
Quest developer mode and USB debugging are optional extras, not required for normal play.
Air Link performance depends on your PC and Wi-Fi. No room scan is included in the mod.
'@
$setupInstructions = New-Object System.Windows.Forms.RichTextBox
$setupInstructions.Dock = 'Fill'
$setupInstructions.ReadOnly = $true
$setupInstructions.BorderStyle = 'None'
$setupInstructions.BackColor = $dark
$setupInstructions.ForeColor = $white
$setupInstructions.Font = New-Object System.Drawing.Font('Segoe UI', 10)
$setupInstructions.ScrollBars = 'Vertical'
$setupInstructions.DetectUrls = $false
$setupInstructions.Text = $setupText
$setupTab.Controls.Add($setupInstructions)
$form.Controls.Add($tabs)
$tabs.SelectedTab = $setupTab

[void]$form.ShowDialog()
