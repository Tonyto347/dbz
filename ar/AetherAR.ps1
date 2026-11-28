# AETHER AR -- the launcher window. Once installed it is a player window: the disc and the PC's Link app checked (and
# Link's passthrough edge fix: no black shadow behind the fighters), the mode, Start / Restart / Stop, what the game is
# doing, how to play (Options, Help, Report a problem below). Not installed yet (a fresh clone): 1 the ISO, 2 Install,
# 3 Play, as before.
# Started by the "AETHER AR" shortcut (desktop / Start menu) or "AETHER AR.cmd". Plain WinForms: nothing to install for
# the window itself. The settings live in ar\config.json; start-ar.ps1 reads them (mode, room source, boundary, quick
# start). Help opens the illustrated Quest-controller guide.
#
# QA only (inert otherwise): DBAR_SNAPSHOT=<png> shows the window for ~2 s (on a second screen if there is one), saves
# it as a PNG and closes -- without the one-window lock and the shortcut repair; DBAR_SNAPSHOT_OPTIONS=1 opens Options
# first. AETHER_DEV=1 shows the developer's detailed room scan as a Room choice.
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()
$ar = $PSScriptRoot
$root = Split-Path -Parent $ar
# an adb server this window (or start-ar.ps1, which inherits it) starts has no mDNS discovery: it opened UDP 5353 on
# every network, and a fresh PC asked "allow adb (Publisher: Unknown) on public and private networks?" the first time
# the window opened (empty-PC test in a VM, 04.11.). Nothing here uses mDNS -- USB and adb tcpip/connect do not.
$env:ADB_MDNS = '0'
$launcherErr = Join-Path $ar 'launcher-error.txt'
function Say-Box($m, $icon = 'Warning', $buttons = 'OK', $default = 'Button1') { return [System.Windows.Forms.MessageBox]::Show($m, 'AETHER AR', $buttons, $icon, $default) }

try {   # (anything that goes wrong before the window shows: a plain box and ar\launcher-error.txt -- "I click it and
        # nothing happens" is the worst dead end there is; the same pattern as the Setup window)
# any error inside a click or a timer: a plain box, never .NET's "Unhandled exception" dialog
[System.Windows.Forms.Application]::SetUnhandledExceptionMode('CatchException')
[System.Windows.Forms.Application]::add_ThreadException({ param($s, $e)
    try { [IO.File]::AppendAllText($launcherErr, "$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') window error: $($e.Exception.Message)`r`n") } catch { }
    Say-Box "Something went wrong in the AETHER AR window:`n`n$($e.Exception.Message)`n`nIf it happens again, press Report a problem and email the ZIP to contact@aether-xr.com." 'Error' | Out-Null })

$version = $(try { (Get-Content (Join-Path $ar 'VERSION') -TotalCount 1 -ErrorAction Stop).Trim() } catch { '' })
$title = "AETHER AR $version".Trim()
# one launcher window: it takes a second or two to open with only a busy cursor, and a second double-click opened a
# second window that polled adb too (audit 01.11.) -- a second start brings the first window to the front and ends
$lock = $null
if (-not $env:DBAR_SNAPSHOT) {
    $lock = New-Object System.Threading.Mutex($false, 'Local\AetherAR-launcher')
    $own = $false; try { $own = $lock.WaitOne(0) } catch [System.Threading.AbandonedMutexException] { $own = $true }
    if (-not $own) {
        try {   # (restored too when it is minimized: AppActivate alone leaves it in the taskbar)
            Add-Type -Namespace AetherAR -Name Win -MemberDefinition @'
[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
[DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
[DllImport("user32.dll")] public static extern bool ShowWindowAsync(IntPtr h, int cmd);
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
'@
            # the window of this folder's launcher first (another install's window has the same title), else by title
            $h = [IntPtr]::Zero
            foreach ($lw in @(Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ProcessId -ne $PID -and $_.CommandLine -and $_.CommandLine.Contains("$ar\AetherAR.ps1") })) {
                $wp = Get-Process -Id $lw.ProcessId -ErrorAction SilentlyContinue; if ($wp -and $wp.MainWindowHandle -ne [IntPtr]::Zero) { $h = $wp.MainWindowHandle; break }
            }
            if ($h -eq [IntPtr]::Zero) { $h = [AetherAR.Win]::FindWindow($null, $title) }
            if ($h -ne [IntPtr]::Zero) { if ([AetherAR.Win]::IsIconic($h)) { [void][AetherAR.Win]::ShowWindowAsync($h, 9) }; [void][AetherAR.Win]::SetForegroundWindow($h) }
        } catch { }
        exit 0
    }
}
# the Start-menu entry, and a desktop shortcut that points to another folder (the folder was moved), set right at
# every start (ar\shortcuts.ps1, shared with the install; with -Repair it never adds a desktop shortcut). In a scope
# of its own, and never in the way of the window.
$scHelper = Join-Path $ar 'shortcuts.ps1'
# the Link passthrough edge fix's functions (ar\shortcuts.ps1: Enable-/Disable-AetherLinkEdgeFix, Get-AetherLinkEdge,
# Restart-AetherLinkServer) in this window's own scope; without them its line says so (Update-EdgeLine)
$script:edgeHelpers = $false
if (Test-Path -LiteralPath $scHelper) { try { . $scHelper; $script:edgeHelpers = [bool](Get-Command Get-AetherLinkEdge -ErrorAction SilentlyContinue) } catch { } }
# (smooth Link over the cable, 1.0.16: Enable-/Disable-AetherLinkRateFix, Get-AetherLinkRate from the same file)
$script:rateHelpers = $script:edgeHelpers -and [bool](Get-Command Get-AetherLinkRate -ErrorAction SilentlyContinue)

$cfgPath = Join-Path $ar 'config.json'
$installLog = Join-Path $ar 'install.log'
$exe = Join-Path $root 'build\ps2xRuntime\ps2EntryRunner.exe'
$statusFile = Join-Path $ar 'status.txt'
$gameErr = Join-Path $root 'build\ps2xRuntime\ar-error.txt'   # (the game's own stop reason, see Update-Status)
$devMode = $env:AETHER_DEV -eq '1'
function Read-Cfg { if (Test-Path $cfgPath) { try { return Get-Content $cfgPath -Raw | ConvertFrom-Json } catch {} }; return $null }
function Set-Cfg([hashtable]$changes) {
    $c = Read-Cfg; if (-not $c) { return }
    foreach ($k in $changes.Keys) { if ($c.PSObject.Properties.Name -contains $k) { $c.$k = $changes[$k] } else { $c | Add-Member -NotePropertyName $k -NotePropertyValue $changes[$k] } }
    $c | ConvertTo-Json | Set-Content -Encoding UTF8 $cfgPath
}
function Opt($c, $name, $default) { if ($c -and $c.PSObject.Properties.Name -contains $name -and $null -ne $c.$name -and "$($c.$name)" -ne '') { return $c.$name }; return $default }
# a real adb.exe: not in the temp folder, and no file description (Google ships none; a program merely named adb.exe
# -- a test dummy was ping.exe, "TCP/IP Ping Command" -- has one)
function Is-RealAdb($p) {
    if (-not $p -or -not (Test-Path -LiteralPath $p -PathType Leaf)) { return $false }
    foreach ($tmp in @([IO.Path]::GetTempPath(), $env:TEMP)) { if ($tmp -and $p.StartsWith($tmp.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) { return $false } }
    try { return -not [Diagnostics.FileVersionInfo]::GetVersionInfo($p).FileDescription } catch { return $false }
}
function Find-Adb {
    # an adb server that already runs first: a client of another version restarts the server and cuts off every
    # other program using it (Android Studio, Unity, SideQuest). Ours (config / ar\platform-tools) before any other,
    # and no adb.exe that is not one (01.11.: a dummy adb.exe froze the window)
    $c = Read-Cfg
    $own = @(@($(if ($c) { "$($c.adb)" }), (Join-Path $ar 'platform-tools\adb.exe')) | Where-Object { $_ })
    $run = @(Get-Process adb -ErrorAction SilentlyContinue | Where-Object { $_.Path } | ForEach-Object { $_.Path } | Select-Object -Unique)
    foreach ($p in $run) { if ($own -contains $p -and (Is-RealAdb $p)) { return $p } }
    foreach ($p in $run) { if (Is-RealAdb $p) { return $p } }
    foreach ($p in $own) { if (Is-RealAdb $p) { return $p } }
    $g = Get-Command adb -ErrorAction SilentlyContinue | Select-Object -First 1; if ($g -and (Is-RealAdb $g.Source)) { return $g.Source }
    return $null
}
# a program run hidden with a time limit: its output, or $null when it did not finish in time (then killed). Every adb
# call goes through it -- the status tick ran "& adb" on the window's thread with no limit, and a hung adb server, a
# stalled Wi-Fi connection or a wrong adb.exe froze the whole window (01.11.)
function Run-Exe([string]$file, [string[]]$a, [int]$ms) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo($file)
    $psi.Arguments = (@($a | ForEach-Object { if ($_ -eq '' -or $_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ } })) -join ' '
    $psi.UseShellExecute = $false; $psi.CreateNoWindow = $true; $psi.RedirectStandardOutput = $true; $psi.RedirectStandardError = $true
    $p = $null
    try {
        $p = [System.Diagnostics.Process]::Start($psi)
        $out = $p.StandardOutput.ReadToEndAsync(); $null = $p.StandardError.ReadToEndAsync()
        if (-not $p.WaitForExit([Math]::Max(1, $ms))) { try { $p.Kill() } catch { }; return $null }
        if (-not $out.Wait(1000)) { return '' }   # (a server it started that holds the pipe: never waited for)
        return (@($out.Result -split "`r?`n") | Where-Object { $_ -ne '' }) -join "`n"
    } catch { return '' } finally { if ($p) { $p.Dispose() } }
}
# adb with a limit (3 s by default); after a call that did not answer, adb is left alone for 20 s (else every tick
# froze the window for the full limit) -- -Force for Stop's boundary reset
$script:adbQuietUntil = [datetime]::MinValue
function Adb([string[]]$a, [int]$ms = 3000, [switch]$Force) {
    if (-not $Force -and [datetime]::UtcNow -lt $script:adbQuietUntil) { return '' }
    $adb = Find-Adb; if (-not $adb) { return '' }
    $r = Run-Exe $adb $a $ms
    if ($null -eq $r) { $script:adbQuietUntil = [datetime]::UtcNow.AddSeconds(20); return '' }
    return $r
}
function Adb-NoAnswer { return [datetime]::UtcNow -lt $script:adbQuietUntil }
# the headsets adb sees ("device", not "unauthorized" / "offline")
function Adb-Devices([switch]$Force) { @(((Adb @('devices') -Force:$Force) -split "`n") | Where-Object { $_ -match "`tdevice$" } | ForEach-Object { ($_ -split "`t")[0] }) }
function Installed { return (Test-Path $exe) -and (Test-Path (Join-Path $root 'games\bt3\work\SLUS_216.78')) -and (Read-Cfg) }
# (not a game process that cannot end any more: one thread left, stuck in the system after a lost headset session. It
# read "Running" and blocked Start until the PC was restarted -- 15.11.; a new game starts fine beside it)
function Game-Procs { Get-Process ps2EntryRunner -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe -and $(try { $_.Threads.Count -gt 1 } catch { $true }) } }
# the start script of THIS install (it waits for the headset before the game appears: a second Start then started a
# second game -- release audit 31.10.)
function Start-Procs { @(Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.CommandLine -and $_.CommandLine.Contains("$ar\start-ar.ps1") }) }
function Is-Active { return [bool](@(Start-Procs).Count -or @(Game-Procs).Count) }
# The PC's active OpenXR runtime must be Meta's Link: with SteamVR / Virtual Desktop / none the headset showed a black
# void and no room, without a word (release audit 31.10.). The PC app is "Meta Horizon Link" since 2026 (formerly Meta
# Quest Link; the labels below are the ones its 1.115 shows).
function OpenXR-Runtime { try { return "$((Get-ItemProperty 'HKLM:\SOFTWARE\Khronos\OpenXR\1' -ErrorAction Stop).ActiveRuntime)" } catch { return '' } }
# what to do, or '' when it is fine
function OpenXR-Problem {
    $rt = OpenXR-Runtime
    if (-not $rt) { return "No OpenXR runtime is set up on this PC. Install the Meta Horizon Link app (formerly Meta Quest Link; meta.com/quest/setup), open it, and make it the OpenXR runtime: Settings > General > OpenXR Runtime > Set Meta Horizon Link as active. Then press Start again." }
    if ($rt -notmatch 'oculus|meta') { return "The PC's active OpenXR runtime is`n$rt`n`nAETHER AR needs Meta Horizon Link: in the Meta Horizon Link app on this PC (formerly Meta Quest Link) open Settings > General > OpenXR Runtime > Set Meta Horizon Link as active. Then press Start again." }
    return ''
}
# The Link app's Beta settings, read on this PC before Start: with one of them off the game quit seconds after Start,
# its reason in a box on this monitor while the player was already in the headset (audit 01.11.). The app keeps them as
# DWORDs, missing = never turned on: ExperimentalExtensions = "Developer runtime features", PassthroughOverLink,
# SpatialDataOverLink (that one only for the room mode). Its service must run too. A box, not a lock: a renamed value in
# a later Link version must never keep anyone from playing ("Start anyway?").
function Link-Problems([bool]$room) {
    $k = $null; try { $k = Get-ItemProperty 'HKCU:\Software\Oculus VR, LLC\Oculus' -ErrorAction Stop } catch { }
    $want = [ordered]@{ ExperimentalExtensions = 'Developer runtime features'; PassthroughOverLink = 'Passthrough over Meta Horizon Link' }
    if ($room) { $want.SpatialDataOverLink = 'Spatial data over Meta Horizon Link' }
    $off = @(); foreach ($n in $want.Keys) { $v = $null; if ($k) { $v = $k.$n }; if ("$v" -ne '1') { $off += $want[$n] } }
    $svc = Get-Service OVRService -ErrorAction SilentlyContinue
    return [pscustomobject]@{ Off = $off; NotRunning = (-not $svc -or $svc.Status -ne 'Running') }
}

# ---- window
$orange = [System.Drawing.Color]::FromArgb(255, 140, 0); $dark = [System.Drawing.Color]::FromArgb(24, 26, 32); $panel = [System.Drawing.Color]::FromArgb(36, 39, 48)
$white = [System.Drawing.Color]::White; $silver = [System.Drawing.Color]::Silver; $green = [System.Drawing.Color]::LightGreen; $salmon = [System.Drawing.Color]::Salmon
$W = 704   # the client width; the content runs from x 24 to 686
$f = New-Object System.Windows.Forms.Form
$f.Text = $title; $f.StartPosition = 'CenterScreen'; $f.ClientSize = New-Object System.Drawing.Size($W, 640)
$f.BackColor = $dark; $f.ForeColor = $white; $f.FormBorderStyle = 'FixedSingle'; $f.MaximizeBox = $false
$f.Font = New-Object System.Drawing.Font('Segoe UI', 10)
$ico = Join-Path $ar 'aether-ar.ico'
if (Test-Path -LiteralPath $ico) { try { $f.Icon = New-Object System.Drawing.Icon($ico) } catch { } }
function Label($text, $x, $y, $w, $h, $size = 10, $bold = $false, $color = $null, $parent = $f) {
    $l = New-Object System.Windows.Forms.Label; $l.Text = $text; $l.Location = New-Object System.Drawing.Point($x, $y); $l.Size = New-Object System.Drawing.Size($w, $h)
    $l.Font = New-Object System.Drawing.Font('Segoe UI', $size, $(if ($bold) { [System.Drawing.FontStyle]::Bold } else { [System.Drawing.FontStyle]::Regular }))
    if ($color) { $l.ForeColor = $color }; $parent.Controls.Add($l); return $l
}
function Button($text, $x, $y, $w, $h, $accent = $false, $parent = $f) {
    $b = New-Object System.Windows.Forms.Button; $b.Text = $text; $b.Location = New-Object System.Drawing.Point($x, $y); $b.Size = New-Object System.Drawing.Size($w, $h)
    $b.FlatStyle = 'Flat'; $b.BackColor = $(if ($accent) { $orange } else { $panel }); $b.ForeColor = $(if ($accent) { [System.Drawing.Color]::Black } else { $white })
    $b.FlatAppearance.BorderColor = $orange; $parent.Controls.Add($b); return $b
}
function Combo($items, $x, $y, $w, $parent = $f) {
    $c = New-Object System.Windows.Forms.ComboBox; $c.DropDownStyle = 'DropDownList'; $c.Location = New-Object System.Drawing.Point($x, $y); $c.Size = New-Object System.Drawing.Size($w, 26)
    $c.BackColor = $panel; $c.ForeColor = $white; $c.FlatStyle = 'Flat'; foreach ($i in $items) { [void]$c.Items.Add($i) }; $parent.Controls.Add($c); return $c
}
function Check($text, $x, $y, $w, $parent = $f, $h = 26) {
    $c = New-Object System.Windows.Forms.CheckBox; $c.Text = $text; $c.Location = New-Object System.Drawing.Point($x, $y); $c.Size = New-Object System.Drawing.Size($w, $h); $parent.Controls.Add($c); return $c
}
# the window is a stack of rows (Update-Layout shows the ones the state needs, one under the other)
function Row($h) { $p = New-Object System.Windows.Forms.Panel; $p.Location = New-Object System.Drawing.Point(0, 0); $p.Size = New-Object System.Drawing.Size(($W - 8), $h); $f.Controls.Add($p); return $p }
function Set-Accent($b, [bool]$on) {
    $on = $on -and $b.Enabled
    $b.BackColor = $(if ($on) { $orange } else { $panel }); $b.ForeColor = $(if ($on) { [System.Drawing.Color]::Black } else { $white })
}

$pHead = Row 84
Label 'AETHER AR' 24 14 186 40 22 $true $orange $pHead | Out-Null   # (186 wide: wider, it covered the "v1" of the version)
if ($version) { Label "v$version" 214 28 200 24 10 $false $silver $pHead | Out-Null }
Label 'Unofficial mixed-reality mod for Budokai Tenkaichi 3 -- Meta Quest, Link or Air Link. Bring your own disc (USA ISO).' 26 56 660 22 9 $false $null $pHead | Out-Null

function Pick-Iso {
    $d = New-Object System.Windows.Forms.OpenFileDialog; $d.Filter = 'PS2 disc image (*.iso)|*.iso|All files (*.*)|*.*'; $d.Title = 'Your Budokai Tenkaichi 3 disc image (USA)'
    try { $dir = Split-Path -Parent ($iso.Text.Trim().Trim('"')); if ($dir -and (Test-Path -LiteralPath $dir -PathType Container)) { $d.InitialDirectory = $dir } } catch { }
    if ($d.ShowDialog() -eq 'OK') { return $d.FileName }; return $null
}
# the disc checked (the USA BT3: check-iso.ps1) and saved for Start; $false and a box when it cannot be used
function Use-Iso($path) {
    # the check reads the disc: from a USB stick or a cloud-only file that takes a while -- said, with a wait cursor
    $runState.Text = 'Checking the ISO ...'; $runState.ForeColor = $orange; $f.UseWaitCursor = $true; $f.Refresh()
    try { & (Join-Path $ar 'check-iso.ps1') -Iso $path -Work (Join-Path $root 'build\iso-check') | Out-Null }
    catch { $f.UseWaitCursor = $false; $runState.Text = ''; Say-Box "This ISO cannot be used:`n`n$($_.Exception.Message)" | Out-Null; return $false }
    $f.UseWaitCursor = $false; $runState.Text = ''
    Set-Cfg @{ iso = $path }; $iso.Text = $path; return $true
}

# 1. ISO + 2. Install (not installed yet)
$pIso = Row 76
Label '1  Your game disc (ISO)' 24 6 400 24 12 $true $null $pIso | Out-Null
$iso = New-Object System.Windows.Forms.TextBox; $iso.Location = New-Object System.Drawing.Point(26, 36); $iso.Size = New-Object System.Drawing.Size(540, 26)
$iso.BackColor = $panel; $iso.ForeColor = $white; $pIso.Controls.Add($iso)
$cfg0 = Read-Cfg; if ($cfg0) { $iso.Text = $cfg0.iso }
$browse = Button 'Browse...' 576 34 110 30 $false $pIso
$browse.Add_Click({ $p = Pick-Iso; if ($p) { $iso.Text = $p } })
$pInst = Row 80
Label '2  Install (builds the AR edition from your disc, 30-60 min the first time)' 24 6 660 24 12 $true $null $pInst | Out-Null
$install = Button 'Install' 26 36 160 36 $true $pInst
$instState = Label 'not installed yet' 200 44 480 24 10 $false $silver $pInst

# installed: what is there and whether the PC is ready (refreshed by the status tick)
$pReady = Row 116
$lblInst = Label '' 26 8 418 22 10 $false $white $pReady; $lblInst.AutoEllipsis = $true
$changeDisc = Button 'Change disc...' 452 4 126 28 $false $pReady; $changeDisc.Font = New-Object System.Drawing.Font('Segoe UI', 9)
$repairB = Button 'Repair...' 586 4 100 28 $false $pReady; $repairB.Font = New-Object System.Drawing.Font('Segoe UI', 9)
$lblDisc = Label '' 26 38 660 22 10 $false $green $pReady
$lblLink = Label '' 26 62 660 22 10 $false $green $pReady
$lblEdge = Label '' 26 86 660 22 10 $false $green $pReady   # (the Link passthrough edge fix, Update-EdgeLine)
$readyTip = New-Object System.Windows.Forms.ToolTip; $readyTip.AutoPopDelay = 30000
$readyTip.SetToolTip($repairB, 'Builds AETHER AR again from your disc. Only needed if something is broken -- takes 30-60 min.')
$edgeTipText = "Meta Horizon Link sends the headset the picture's transparency at a lower size and stretches it back slightly wrong:`na black, slightly offset shadow behind the fighters and the aiming ray. AETHER AR turns on Link's own setting for it`n(for your Windows user only). Link reads it when it starts, so Link restarts once after it changes. Off: Options."
$rateTipText = "Started from the headset's Quick Settings, Link over the cable sends a fixed 200 Mbit/s that the Quest cannot decode in time:`nthe picture, the HUD and every button lag more and more. AETHER AR sets Link to a steady 100 Mbit/s (a Meta Horizon Link setting`nfor your Windows user). Link reads it when it starts, so Link restarts once after it changes. On Air Link with weak Wi-Fi: turn it off in Options."
$readyTip.SetToolTip($lblEdge, $edgeTipText + "`n`n" + $rateTipText)

# the install's log: only while an install runs or after one failed (an empty black box looked broken -- audit 01.11.)
$pLog = Row 124
$logHead = Label '' 26 2 660 22 9 $false $silver $pLog
$log = New-Object System.Windows.Forms.TextBox; $log.Multiline = $true; $log.ReadOnly = $true; $log.ScrollBars = 'Vertical'
$log.Location = New-Object System.Drawing.Point(26, 26); $log.Size = New-Object System.Drawing.Size(660, 90); $log.BackColor = [System.Drawing.Color]::Black
$log.ForeColor = [System.Drawing.Color]::FromArgb(180, 220, 180); $log.Font = New-Object System.Drawing.Font('Consolas', 8); $pLog.Controls.Add($log)
$script:installProc = $null
# a failed install stays said until the next Install: the next tick showed 'installed -- ready to play' (the old
# build) or 'not installed yet' again (release audit 31.10.)
$script:installFailed = $false
$script:repairing = $false
function Run-Install([bool]$repair) {
    # (-LiteralPath: "Dragon Ball Z [SLUS-21678].iso" is a file name, not a wildcard -- release audit 31.10.; quotes and
    # spaces around it go: Windows' "Copy as path" pastes it in quotes)
    $iso.Text = $iso.Text.Trim().Trim('"').Trim()
    if (-not $iso.Text -or -not (Test-Path -LiteralPath $iso.Text -PathType Leaf)) {
        $m = $(if ($repair) { "Your disc image is not at '$($iso.Text)' any more. Press Change disc... first (or plug its drive in)." } else { 'Choose your Budokai Tenkaichi 3 USA ISO first.' })
        Say-Box $m 'Information' | Out-Null; return
    }
    if ($script:installProc -and -not $script:installProc.HasExited) { return }
    # (the build's last step replaces the game's .exe: it fails while the game runs)
    if (Is-Active) { Say-Box 'Press Stop first: the game must not run while AETHER AR is installed again.' 'Information' | Out-Null; return }
    $msg = "The installer will set up what is missing (Python, CMake, Ninja, the compiler tools, Android platform-tools) and build the game from your ISO.`n`nWindows may ask for permission a few times. Continue?"
    if ($repair) { $msg = "Repair builds AETHER AR again from your disc. Only needed if something is broken -- it takes 30-60 min.`n`n$msg" }
    if ((Say-Box $msg 'Question' 'YesNo') -ne 'Yes') { return }
    Remove-Item $installLog -ErrorAction SilentlyContinue
    # the paths inside '...' with their quotes doubled (an ISO "Goku's BT3.iso" broke the command) -- PowerShell takes
    # the typographic ones (U+2018/2019/201A/201B, as in a copied "Goku's") for ' too --, and the whole command as one
    # quoted argument: Start-Process joins its arguments with plain spaces, so "My  Games" came out as "My Games"
    # (release audit 31.10.)
    $q = { param($s) $s -replace "(['\u2018\u2019\u201A\u201B])", '$1$1' }   # (.NET regex escapes: this file stays ASCII)
    $cmd = "& '$(& $q "$ar\install.ps1")' -Iso '$(& $q $iso.Text)' -Yes *> '$(& $q $installLog)'; exit `$LASTEXITCODE"
    $script:installProc = Start-Process powershell -WindowStyle Hidden -PassThru -ArgumentList @('-NoProfile', '-Command', "`"$cmd`"")
    $null = $script:installProc.Handle   # (kept now: else an install that ends before the next status tick has no exit code)
    $script:installFailed = $false; $script:repairing = $repair; $log.Text = ''
    Update-Install; Update-Status; Update-Layout
}
$install.Add_Click({ Run-Install $false })
$repairB.Add_Click({ Run-Install $true })
$changeDisc.Add_Click({ $p = Pick-Iso; if ($p -and (Use-Iso $p)) { $script:discTick = 0; Update-Ready; Update-Layout } })

# Play
$pPlay = Row 380
$playHead = Label 'Play' 24 6 660 24 12 $true $null $pPlay
Label 'Mode' 26 40 120 24 10 $false $null $pPlay | Out-Null
# [aroutdoor] Outdoor: no Space Setup room -- the game makes a play area in front of the player (yard, garage, park)
$mode = Combo @('Room -- the fighters in your room', 'Screen -- the game on a big floating screen', 'Outdoor -- a play area in front of you, no room needed') 160 38 526 $pPlay
$srcLabel = Label 'Room' 26 74 120 24 10 $false $null $pPlay
$src = Combo @('Quest room (Space Setup, automatic)', 'Detailed scan (AETHER Room Scan)') 160 72 526 $pPlay
$roomLine = Label "Uses your Quest's Space Setup room." 162 68 524 22 9 $false $silver $pPlay
# the detailed scan needs the developer's own room-scan app: only with AETHER_DEV=1 (release audit 31.10.); for a player
# a drop-down with one entry was a question with nothing to decide (audit 01.11.) -- one plain line instead
if ($devMode) { $roomLine.Visible = $false } else { $srcLabel.Visible = $false; $src.Visible = $false; $src.Items.RemoveAt(1) }
# [arsize] the fighters' size: plain names with the height and where the fight goes; the line under it says how much room
# that size wants (ar\start-ar.ps1 turns it into the game's scale: one uniform scale, so moves, beams and flight stay in
# proportion). 27.11.: a slider with finer steps in between (the game's kSizesCm, the same order); 20-30 cm fight on a
# desk, 40 cm and up on the floor.
$script:sizeCm = @(20, 25, 30, 40, 50, 60, 75, 90, 105, 120, 150, 180)
function Size-Cm { return $script:sizeCm[[Math]::Max(0, [Math]::Min($script:sizeCm.Count - 1, $size.Value))] }
# "60 cm", "1.2 m" -- and where it fights
function Size-Name([int]$cm = (Size-Cm)) {
    $h = $(if ($cm -lt 100) { "$cm cm" } else { [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:0.##} m', $cm / 100.0) })
    $tag = $(if ($cm -eq 20) { ' (classic)' } elseif ($cm -eq 180) { ' (life-size)' } else { '' })
    return "$h$tag -- $(if ($mode.SelectedIndex -eq 2) { 'on the ground' } elseif ($cm -le 30) { 'on your desk' } else { 'on the floor' })"
}
# how much room the size wants (clear floor about 5 x the fighters' height, as the start points and the moves need)
function Size-Hint([int]$cm = (Size-Cm)) {
    if ($mode.SelectedIndex -eq 2) {   # [aroutdoor] the game's play area: about 5 x the height, 3 to 10 m (ar_xr.cpp outdoorSide)
        $side = [Math]::Max(3.0, [Math]::Min(10.0, $cm * 5 / 100.0)); $side = [Math]::Round($side * 2) / 2
        $sideTxt = [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:0.#}', $side)
        return "Outdoors the fight gets a play area of about $sideTxt x $sideTxt m in front of you -- clear, flat ground."
    }
    if ($cm -eq 20) { return 'The classic AETHER size. Fights on your desk or table -- about 1 m of free desk is plenty.' }
    if ($cm -le 30) { return 'A bit bigger, still on your desk or table. Wants a desk about 1.2 m wide.' }
    $side = [Math]::Round($cm * 5 / 100.0 * 2) / 2   # (to half a metre)
    $sideTxt = [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:0.#}', $side)
    $t = "Fights on the floor. Wants about $sideTxt x $sideTxt m of clear floor."
    if ($cm -ge 105) { $t += ' Smaller rooms work, but the fighters hit the walls a lot.' }
    return $t
}
$ys = $(if ($devMode) { 110 } else { 98 })
$sizeLabel = Label 'Fighter size' 26 ($ys + 2) 130 24 10 $false $null $pPlay
# the size now, big and plain, under the name
$sizeValue = Label '' 26 ($ys + 26) 132 22 10 $true $orange $pPlay
$size = New-Object System.Windows.Forms.TrackBar
$size.Location = New-Object System.Drawing.Point(160, ($ys - 4)); $size.Size = New-Object System.Drawing.Size(526, 45)
$size.Minimum = 0; $size.Maximum = $script:sizeCm.Count - 1; $size.SmallChange = 1; $size.LargeChange = 1
$size.TickFrequency = 1; $size.TickStyle = 'BottomRight'; $size.BackColor = $dark
$pPlay.Controls.Add($size)
# (no mouse wheel: scrolling the window over the slider changed the size -- a live resize while playing)
$size.Add_MouseWheel({ param($s, $e) if ($e -is [System.Windows.Forms.HandledMouseEventArgs]) { $e.Handled = $true } })
# the slider's ends and the desk / floor change, under it
Label 'smaller' 166 ($ys + 42) 80 18 8 $false $silver $pPlay | Out-Null
Label 'bigger' 636 ($ys + 42) 50 18 8 $false $silver $pPlay | Out-Null
$sizeLine = Label '' 162 ($ys + 62) 524 36 9 $false $silver $pPlay
$sizeTip = New-Object System.Windows.Forms.ToolTip; $sizeTip.AutoPopDelay = 20000
$sizeTip.SetToolTip($size, 'How tall Goku and the others stand in your room, from 20 cm to 1.8 m. Everything grows together -- moves, beams and flying -- so fights play the same at every size. While the game runs, a change applies at once (no restart). In the headset: hold Menu and push the right stick up (bigger) or down (smaller).')
function Update-SizeLine {
    $sizeValue.Text = (Size-Name).Split(' ')[0] + ' ' + (Size-Name).Split(' ')[1]
    if ($mode.SelectedIndex -eq 1) { $sizeLine.Text = 'Screen mode shows the game on a floating screen -- the fighter size only applies to Room mode.'; $size.Enabled = $false; $sizeLine.ForeColor = $silver; return }
    $size.Enabled = $true
    $sizeLine.Text = "$(Size-Name). $(Size-Hint)"
    $sizeLine.ForeColor = $(if ((Size-Cm) -ge 105) { $orange } else { $silver })   # (the big sizes: a warning colour)
}
$yb = $ys + 104
$start = Button 'Start' 26 $yb 200 48 $true $pPlay
$restart = Button 'Restart' 240 $yb 150 48 $false $pPlay
$stop = Button 'Stop' 404 $yb 120 48 $false $pPlay
# what the start script / the game is doing (ar\status.txt), coloured by what it means. Two lines, taller for a longer
# reason (the game's "no room" text is ~340 characters; it ended in "..." before -- audit 01.11.), the tooltip keeps it
$runState = Label '' 26 ($yb + 56) 660 44 10 $true $silver $pPlay
$runTip = New-Object System.Windows.Forms.ToolTip; $runTip.AutoPopDelay = 30000
# how to play: the real order (Start first, then the headset), the few controls a first-timer needs, one way to end
# (the old grey 9 pt line said "aim and pull the trigger to place the fight", which the game does by itself -- audit
# 01.11.). The full mapping is in the illustrated controller guide (Help).
$howBox = New-Object System.Windows.Forms.Panel; $howBox.BackColor = $panel; $pPlay.Controls.Add($howBox)
Label 'How to play' 12 8 300 20 10 $true $orange $howBox | Out-Null
$howText = Label '' 12 30 638 100 10 $false $white $howBox
function HowTo-Text {
    $three = $(if ($mode.SelectedIndex -eq 1) { '3. The game shows on a big screen floating in front of you -- no room needed.' }
              elseif ($mode.SelectedIndex -eq 2) { "3. The fight starts on the ground in front of you (the play area). To move the play area: face where you want it and hold Menu for 3 s. The Quest's boundary stays on." }
              elseif ((Size-Cm) -gt 30) { '3. The fight starts on the floor by itself -- look around for it. To move it: point a controller at a spot (cyan ring = OK, red = not here) and pull the trigger; in a fight, press both sticks in first.' }
              else { '3. The fight starts on your desk or table by itself -- look around for it. To move it: point a controller at a spot (cyan ring = OK, red = not here) and pull the trigger; in a fight, press both sticks in first.' })
    return ("1. Press Start, then put the headset on and turn on Link in it (Quick Settings > Link, or Air Link). The game appears by itself. Headset already on? Press Start from Link's desktop view.",
            '2. After about 25 s of logos: menus = left stick + A, B = back. The trigger does not select.',
            $three,
            '4. Pause = Menu button. To end: take the headset off and press Stop here.') -join "`n"
}
# the how-to box under the status line, the row as tall as both
function Place-Play { $howBox.Location = New-Object System.Drawing.Point(24, ($runState.Bottom + 8)); $pPlay.Height = $howBox.Bottom + 10 }
function Update-HowTo {
    $howText.Text = HowTo-Text
    $h = $howText.GetPreferredSize((New-Object System.Drawing.Size(638, 0))).Height
    $howText.Height = $h; $howBox.Size = New-Object System.Drawing.Size(662, (40 + $h)); Place-Play
}

# the headset (optional: adb), Options, Help, Report a problem
$pBottom = Row 76
$hs = Label 'Headset details: checking ...' 26 6 660 22 9 $false $silver $pBottom
$optBtn = Button 'Options  v' 26 34 130 34 $false $pBottom
$help = Button 'Help' 166 34 100 34 $false $pBottom
$helpTip = New-Object System.Windows.Forms.ToolTip
$helpTip.SetToolTip($help, 'Open the illustrated Quest-to-PS2 controller guide.')
$report = Button 'Report a problem' 276 34 170 34 $false $pBottom
$pOpts = Row 320
$optBox = New-Object System.Windows.Forms.Panel; $optBox.Location = New-Object System.Drawing.Point(24, 0); $optBox.Size = New-Object System.Drawing.Size(662, 310); $optBox.BackColor = $panel; $pOpts.Controls.Add($optBox)
$quick = Check 'Quick start: skip the logos and the opening movie, straight to New Game / Continue (off: the intro plays)' 12 8 640 $optBox 42
$boundText = 'Turn the Quest boundary off while playing'
$bound = Check $boundText 12 52 640 $optBox 42
# the Link passthrough edge fix, on by default (off: what was there before it is put back -- Apply-EdgeFix)
$edgeFix = Check 'Link passthrough edge fix: no black shadow behind the fighters (a Meta Horizon Link setting for your Windows user; Link restarts once when it changes)' 12 96 640 $optBox 42
$readyTip.SetToolTip($edgeFix, $edgeTipText)
# smooth Link over the cable, on by default (off: what was there before it is put back -- Apply-EdgeFix)
$rateFix = Check 'Smooth Link over the cable: a steady 100 Mbit/s, so the picture and the buttons do not lag (a Meta Horizon Link setting; off for Air Link on weak Wi-Fi)' 12 140 640 $optBox 42
$readyTip.SetToolTip($rateFix, $rateTipText)
# [arscan] the room scanned anew before every game (ar\roomscan: the headset app opens Space Setup, like SM64-Quest-3)
$scanFirst = Check 'Scan the room before each game: Space Setup opens in the headset when you press Start (needs the USB cable and developer mode; Room mode only)' 12 184 640 $optBox 42
$wifi = Button 'Headset status over Wi-Fi (optional)' 12 232 300 32 $false $optBox
Label 'Needs developer mode (see Help): the headset details and the boundary option without the cable. Air Link itself needs nothing here -- turn it on in the headset (Quick Settings > Link > Air Link).' 12 268 640 36 9 $false $silver $optBox | Out-Null
$script:optsOpen = $false
$optBtn.Add_Click({
    $script:optsOpen = -not $script:optsOpen; $optBtn.Text = $(if ($script:optsOpen) { 'Options  ^' } else { 'Options  v' })
    Update-Layout; if ($script:optsOpen) { $f.ScrollControlIntoView($pOpts) }
})

$c = Read-Cfg
$mode.SelectedIndex = $(switch ((Opt $c 'mode' 'room')) { 'screen' { 1 } 'outdoor' { 2 } default { 0 } })   # (an old config's 'portal' = room)
$src.SelectedIndex = $(if ($devMode -and (Opt $c 'roomSource' 'quest') -eq 'scan') { 1 } else { 0 })
$bound.Checked = [bool](Opt $c 'boundaryOff' $false); $quick.Checked = [bool](Opt $c 'quickStart' $true)
$edgeFix.Checked = [bool](Opt $c 'linkEdgeFix' $true)
$rateFix.Checked = [bool](Opt $c 'linkRateFix' $true)
$scanFirst.Checked = [bool](Opt $c 'scanBeforePlay' $true)
$size.Value = [Math]::Max(0, [Array]::IndexOf($script:sizeCm, [int](Opt $c 'fighterSize' 20)))   # [arsize] (unknown value: 20 cm)
$script:pendingRestart = $false
function Save-Settings {
    Set-Cfg @{ mode = @('room', 'screen', 'outdoor')[$mode.SelectedIndex]
               roomSource = @('quest', 'scan')[$src.SelectedIndex]; boundaryOff = $bound.Checked; quickStart = $quick.Checked; linkEdgeFix = $edgeFix.Checked; linkRateFix = $rateFix.Checked; scanBeforePlay = $scanFirst.Checked
               fighterSize = (Size-Cm) }
    Update-SizeLine
    $src.Enabled = $mode.SelectedIndex -eq 0
    $roomLine.Text = $(if ($mode.SelectedIndex -eq 0) { "Uses your Quest's Space Setup room." } elseif ($mode.SelectedIndex -eq 2) { "No room needed: a play area on the ground in front of you. The Quest's boundary stays on." } else { 'No room needed: the whole game on a big floating screen.' })
    Update-ArEnv
}
# [artile] a game started from the headset's Link library tile has no start script: it reads savedata\ar.env, which only
# the start script wrote -- so a setting changed here reached a tile start only after the next Start from this window
# (27.11.). Every change now writes it here too, the same keys as ar\start-ar.ps1 (keep the two in step).
function Update-ArEnv {
    try {
        $c = Read-Cfg
        if (-not $c -or -not $c.iso) { return }   # (not installed yet: nothing to start)
        $exeDir = Split-Path $exe
        if (-not (Test-Path -LiteralPath $exeDir)) { return }
        $v = [ordered]@{
            PS2X_ELF = (Join-Path $root 'games\bt3\work\SLUS_216.78'); PS2X_CD_IMAGE = $c.iso
            PS2X_SEAMVK = '1'; PS2X_VK_NATIVE = '1'; PS2X_SEAMVK_SCALE = '3'
            PS2X_ASYNC_KICK = '0'; PS2X_SEAMVK_GPUDECODE_MIN = '65536'
            PS2X_AR_XR = '1'; PS2X_AUDIO_DEVICE = 'Oculus Virtual Audio'
        }
        if ($quick.Checked) { $v.PS2X_AUTOTITLE = '2'; $v.PS2X_TURBO = '8' }
        $v.PS2X_AR_SCAN = 'none'
        if ($mode.SelectedIndex -eq 1) { $v.PS2X_AR_SCREEN = '1' }
        if ($mode.SelectedIndex -eq 2) { $v.PS2X_AR_OUTDOOR = '1' }
        $cm = Size-Cm
        if ($mode.SelectedIndex -ne 1 -and $cm -ne 20) { $v.PS2X_AR_UNITS_PER_M = [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:0.##}', 1180.0 / $cm) }
        $adbPath = $(if ($c.adb -and (Test-Path -LiteralPath $c.adb)) { $c.adb } else { $p = Join-Path $env:LOCALAPPDATA 'Android\Sdk\platform-tools\adb.exe'; if (Test-Path -LiteralPath $p) { $p } else { '' } })
        if ($adbPath) { $v.AETHER_ADB = $adbPath }
        New-Item -ItemType Directory -Force -Path (Join-Path $exeDir 'savedata') | Out-Null
        # (the same bytes as start-ar.ps1: the runner reads them as ANSI, no byte-order mark)
        $enc = [Text.Encoding]::Default; if ($enc.CodePage -eq 65001) { $enc = New-Object Text.UTF8Encoding($false) }
        [IO.File]::WriteAllLines((Join-Path $exeDir 'savedata\ar.env'), [string[]]@($v.Keys | ForEach-Object { "$_=$($v[$_])" }), $enc)
    } catch { }
}
# a change while the game runs counts at the next start: said, and Restart lit (audit 01.11.)
function Setting-Changed {
    Save-Settings; Update-HowTo
    if (Installed) { Update-Ready }
    Update-Layout
    if (Is-Active) { $script:pendingRestart = $true; Update-Status }
}
foreach ($ctl in @($mode, $src)) { $ctl.Add_SelectedIndexChanged({ Setting-Changed }) }
# [arresize] the fighter size changes LIVE while the game runs: the window leaves the size in ar-size.request next to the
# game, and the game rebuilds the room at the new size (no restart, no new headset session). Not running: kept for the
# next Start as before. The other way round: a size chosen in the headset (Menu + right stick) comes back in
# ar-size.current, and the list follows (Sync-SizeFromGame) -- so the next Start keeps it too.
$script:syncingSize = $false
$size.Add_ValueChanged({
    if ($script:syncingSize) { return }
    Save-Settings; Update-HowTo
    if ((Is-Active) -and $mode.SelectedIndex -ne 1) {
        $cm = Size-Cm
        try {
            [IO.File]::WriteAllText((Join-Path (Split-Path $exe) 'ar-size.request'), "$cm")
            $sizeLine.Text = "Sent to the game: the fighters change to $(Size-Name) in a moment -- no restart needed."
            $sizeLine.ForeColor = $green
        } catch { $sizeLine.Text = "Could not send the size to the game ($($_.Exception.Message)) -- press Restart instead." }
    }
    Update-Layout
})
function Sync-SizeFromGame {
    $cur = Join-Path (Split-Path $exe) 'ar-size.current'
    if (-not (Test-Path -LiteralPath $cur)) { return }
    $cm = 0
    try { $cm = [int]((Get-Content -LiteralPath $cur -Raw).Trim()) } catch { }
    Remove-Item -LiteralPath $cur -ErrorAction SilentlyContinue
    $i = [Array]::IndexOf($script:sizeCm, $cm)
    if ($i -lt 0) { return }
    if ($size.Value -ne $i) {
        $script:syncingSize = $true
        try { $size.Value = $i; Save-Settings; Update-HowTo } finally { $script:syncingSize = $false }
    }
    $sizeLine.Text = "The game now runs at $(Size-Name)."
    $sizeLine.ForeColor = $green
}
foreach ($ctl in @($bound, $quick, $scanFirst)) { $ctl.Add_CheckedChanged({ Setting-Changed }) }

# ---- the Link passthrough edge fix (ar\shortcuts.ps1 has the why). Testers saw a black, slightly offset shadow behind
# the fighters and the aiming ray: Link's own way of sending the transparency. The fix is a Link setting for this
# Windows user that the install turns on; this window turns it on too when it is missing (an install from before 1.0.14,
# or removed since) and, turned off in Options, puts back what was there before. Its line under the Link line says
# where it stands, Start restarts Link once so it is read (Restart-LinkForEdgeFix). Never in a QA snapshot: that one
# only shows the window.
$script:edgeError = ''; $script:rateError = ''
function Apply-EdgeFix {
    if ($env:DBAR_SNAPSHOT -or -not $script:edgeHelpers -or -not (Installed)) { return }
    try {
        if ($edgeFix.Checked) { [void](Enable-AetherLinkEdgeFix) } else { [void](Disable-AetherLinkEdgeFix) }
        $script:edgeError = ''
    } catch { $script:edgeError = "$($_.Exception.Message)" }
    if (-not $script:rateHelpers) { return }
    # [linkrate] smooth Link over the cable (1.0.16): the same way, its own note (ar\shortcuts.ps1 has the why)
    try {
        if ($rateFix.Checked) { [void](Enable-AetherLinkRateFix) } else { [void](Disable-AetherLinkRateFix) }
        $script:rateError = ''
    } catch { $script:rateError = "$($_.Exception.Message)" }
}
function Edge-State { if (-not $script:edgeHelpers) { return $null }; try { return Get-AetherLinkEdge } catch { return $null } }
function Rate-State { if (-not $script:rateHelpers) { return $null }; try { return Get-AetherLinkRate } catch { return $null } }
function Update-EdgeLine {
    $e = Edge-State
    if (-not $script:edgeHelpers) { $t = 'Link passthrough edge fix: cannot be checked (ar\shortcuts.ps1 is missing -- press Repair...)'; $col = $salmon }
    elseif (-not $e) { $t = 'Link passthrough edge fix: cannot be checked right now'; $col = $salmon }
    elseif (-not $edgeFix.Checked) {
        $t = $(if ($e.On) { "Link passthrough edge fix: off in Options (this PC has Link's setting on by its own)" } else { 'Link passthrough edge fix: off (Options) -- a black shadow may show behind the fighters' })
        $col = $silver
    }
    elseif ($script:edgeError) { $t = "Link passthrough edge fix: could not be turned on ($($script:edgeError)) -- press Report a problem"; $col = $salmon }
    elseif (-not $e.On) { $t = 'Link passthrough edge fix: not on yet -- close this window and open AETHER AR again'; $col = $salmon }
    elseif ($e.RestartDue) { $t = 'Link passthrough edge fix: on -- Link restarts once when you press Start'; $col = $orange }
    elseif ($e.Stale) { $t = 'Link passthrough edge fix: on -- it takes effect after the next PC restart (Link could not be restarted)'; $col = $orange }
    else { $t = 'Link passthrough edge fix: on (no black shadow behind the fighters)'; $col = $green }
    # [linkrate] the second line: smooth Link over the cable (1.0.16); the label takes the more urgent colour of the two
    $r = Rate-State
    if (-not $script:rateHelpers) { $t2 = 'Smooth Link over the cable: cannot be checked (ar\shortcuts.ps1 is out of date -- press Repair...)'; $col2 = $salmon }
    elseif (-not $r) { $t2 = 'Smooth Link over the cable: cannot be checked right now'; $col2 = $salmon }
    elseif (-not $rateFix.Checked) {
        $t2 = $(if ($r.On) { "Smooth Link over the cable: off in Options (this PC has Link's 100 Mbit/s on by its own)" } else { 'Smooth Link over the cable: off (Options) -- over the cable the picture and the buttons can lag' })
        $col2 = $silver
    }
    elseif ($script:rateError) { $t2 = "Smooth Link over the cable: could not be turned on ($($script:rateError)) -- press Report a problem"; $col2 = $salmon }
    elseif (-not $r.On) { $t2 = 'Smooth Link over the cable: not on yet -- close this window and open AETHER AR again'; $col2 = $salmon }
    elseif ($r.RestartDue) { $t2 = 'Smooth Link over the cable: on -- Link restarts once when you press Start'; $col2 = $orange }
    elseif ($r.Stale) { $t2 = 'Smooth Link over the cable: on -- it takes effect after the next PC restart (Link could not be restarted)'; $col2 = $orange }
    else { $t2 = 'Smooth Link over the cable: on (a steady 100 Mbit/s, no lag)'; $col2 = $green }
    $rank = { param($c) if ($c -eq $salmon) { 3 } elseif ($c -eq $orange) { 2 } elseif ($c -eq $silver) { 1 } else { 0 } }
    if ((& $rank $col2) -gt (& $rank $col)) { $col = $col2 }
    $t = "$t`n$t2"
    if ($lblEdge.Text -ne $t) { $lblEdge.Text = $t }
    $lblEdge.ForeColor = $col
}
$edgeFix.Add_CheckedChanged({ Save-Settings; Apply-EdgeFix; if (Installed) { Update-Ready }; Update-Layout })
$rateFix.Add_CheckedChanged({ Save-Settings; Apply-EdgeFix; if (Installed) { Update-Ready }; Update-Layout })
# Start: Link's server restarted once when it runs since before the setting was written -- said first, in plain words.
# $false = do not start now (Link is not back; the box said what to do).
$script:linkRestarting = $false
function Restart-LinkForEdgeFix {
    # one restart for both Link settings: the edge fix and smooth Link over the cable ([linkrate], 1.0.16)
    $e = $(if ($edgeFix.Checked) { Edge-State } else { $null })
    $r = $(if ($rateFix.Checked) { Rate-State } else { $null })
    $edgeDue = [bool]($e -and $e.RestartDue); $rateDue = [bool]($r -and $r.RestartDue)
    if (-not $edgeDue -and -not $rateDue) { return $true }
    $what = @()
    if ($edgeDue) { $what += 'removes the black shadow behind the fighters and the aiming ray in the headset' }
    if ($rateDue) { $what += 'keeps Link over the cable at a steady 100 Mbit/s, so the picture and the buttons do not lag' }
    Say-Box ("AETHER AR has turned on Meta Horizon Link settings that " + ($what -join ', and ') + ".`n`n" +
             "Link reads them only when it starts, so the Meta Horizon Link app on this PC restarts once now. It takes a few seconds.`n`n" +
             "If Link is on in the headset, it drops out for a moment: afterwards turn Link on in the headset again if it asks (Quick Settings > Link).") 'Information' | Out-Null
    $script:linkRestarting = $true; $f.UseWaitCursor = $true; Update-Status; $f.Refresh()
    $r = $null
    try { $r = Restart-AetherLinkServer -Pump { [System.Windows.Forms.Application]::DoEvents() } }
    catch { $r = [pscustomobject]@{ Back = $false; Stopped = $false; Why = "$($_.Exception.Message)" } }
    finally { $script:linkRestarting = $false; $f.UseWaitCursor = $false }
    Update-Ready; Update-Status; Update-Layout
    if ($r.Back) { return $true }
    if (-not $r.Stopped) {   # (it runs, but not as this user: it reads the setting after the PC restarts)
        Say-Box "The Meta Horizon Link app on this PC could not be restarted ($($r.Why)).`n`nThe game starts now. The new Link settings take effect after the next restart of this PC." | Out-Null
        return $true
    }
    Say-Box "The Meta Horizon Link app on this PC has not started again yet ($($r.Why)).`n`nOpen it (Start menu: Meta Horizon Link), wait until it shows your headset, then press Start again." | Out-Null
    return $false
}
$src.Add_SelectedIndexChanged({
    if ($src.SelectedIndex -eq 1) {
        $c = Read-Cfg
        if (-not ($c.roomScan -and (Test-Path -LiteralPath $c.roomScan -PathType Leaf))) {
            $d = New-Object System.Windows.Forms.OpenFileDialog; $d.Filter = 'Room scan (*.bin)|*.bin'; $d.Title = 'The room scan (aether-room-play.bin)'
            if ($d.ShowDialog() -eq 'OK') { $wall = Join-Path (Split-Path -LiteralPath $d.FileName) 'mario-room-detail.bin'; Set-Cfg @{ roomScan = $d.FileName; roomWallScan = $(if (Test-Path -LiteralPath $wall -PathType Leaf) { $wall } else { '' }) } }
            else { $src.SelectedIndex = 0 }
        }
    }
})

$script:stopping = $false
function Stop-Game {
    $script:stopping = $true; $script:pendingRestart = $false; Update-Status
    try {
        foreach ($p in @(Game-Procs)) { try { $p.CloseMainWindow() | Out-Null } catch {} }
        # up to 12 s for the game to close, with the window alive (a plain Start-Sleep 4 froze it: "Not responding"). It
        # closes the headset session first (at most 3 s GPU wait + 6 s session); killed before that, with the session
        # still open, the game process could not be ended any more and kept ~1 GB and Link's session (15.11.)
        for ($i = 0; $i -lt 24 -and @(Game-Procs).Count; $i++) { Start-Sleep -Milliseconds 500; [System.Windows.Forms.Application]::DoEvents() }
        if (@(Game-Procs).Count) {
            # 12 s is more than the game's own shutdown needs (3 s GPU wait + 6 s session close), so its headset session is
            # closed or given up by now: ended here. (Never killed earlier: with the session open that left an unkillable
            # process, 15.11.)
            foreach ($p in @(Game-Procs)) { try { Stop-Process -Id $p.Id -Force -ErrorAction Stop } catch {} }
            for ($i = 0; $i -lt 10 -and @(Game-Procs).Count; $i++) { Start-Sleep -Milliseconds 500; [System.Windows.Forms.Application]::DoEvents() }
            if (@(Game-Procs).Count) {
                Say-Box 'The game did not close, even when forced. Restart the Meta Horizon Link app on this PC (or Windows) before the next Start.' 'Warning' | Out-Null
                return
            }
        }
        foreach ($p in (Start-Procs)) {
            try { Stop-Process -Id $p.ProcessId -ErrorAction Stop }
            catch { Say-Box "The start script could not be stopped: $($_.Exception.Message)" 'Warning' | Out-Null; return }
        }
        # the boundary back on: the start script killed above never runs its own reset. On every headset adb sees -- with
        # USB and Wi-Fi at once a plain "adb shell" fails with "more than one device" (release audit 31.10.)
        foreach ($serial in @(Adb-Devices -Force)) { Adb @('-s', $serial, 'shell', 'setprop debug.oculus.guardian_pause 0') 3000 -Force | Out-Null }
        try { [IO.File]::WriteAllText($statusFile, 'Stopped.') } catch { }
    } finally { $script:stopping = $false }
    Update-Status
}
function Start-Game {
    if (-not (Installed)) { Say-Box 'Install first (step 2).' 'Information' | Out-Null; return }
    $why = OpenXR-Problem
    if ($why) { Say-Box $why | Out-Null; return }
    # the Link app's settings before the headset goes on (a box with "Start anyway?", never a lock)
    $lp = Link-Problems ($mode.SelectedIndex -eq 0)
    if ($lp.Off.Count -or $lp.NotRunning) {
        $m = ''
        if ($lp.NotRunning) { $m += "The Meta Horizon Link app (formerly Meta Quest Link) does not seem to run on this PC. Open it (Start menu: Meta Horizon Link).`n`n" }
        if ($lp.Off.Count) {
            $app = $(if ($lp.NotRunning) { 'the Link app' } else { 'the Meta Horizon Link app on this PC (formerly Meta Quest Link)' })
            $m += "In $app open Settings > Beta and turn on:`n$(($lp.Off | ForEach-Object { "    $_" }) -join "`n")`n`nWithout $(if ($lp.Off.Count -gt 1) { 'them' } else { 'it' }) the headset cannot hand the game its camera view or your room, and the game stops right after Start.`n`n"
        }
        $m += 'Start anyway?  (No = change it first, then press Start.)'
        if ((Say-Box $m 'Warning' 'YesNo' 'Button2') -ne 'Yes') { return }
    }
    # an ISO picked with Browse... counts for Start too (only Install saved it before) -- checked first like at the
    # install: a European disc, a CHD or a zipped image went straight to the game (release audit 31.10.)
    $c = Read-Cfg
    $iso.Text = $iso.Text.Trim().Trim('"').Trim()   # (pasted with "Copy as path": in quotes)
    # (-LiteralPath: [ ] in the ISO's name are no wildcards -- release audit 31.10.)
    if ($iso.Text -and (Test-Path -LiteralPath $iso.Text -PathType Leaf) -and $iso.Text -ne $c.iso) { if (-not (Use-Iso $iso.Text)) { return } }
    elseif ($iso.Text -and $iso.Text -ne $c.iso) {   # (a mistyped path: not quietly the old ISO instead)
        Say-Box "There is no file '$($iso.Text)'. Press Change disc... and pick your ISO, then press Start." | Out-Null; $iso.Text = "$($c.iso)"; return
    }
    $isoNow = (Read-Cfg).iso
    if (-not $isoNow -or -not (Test-Path -LiteralPath $isoNow -PathType Leaf)) { Say-Box "Your ISO is not at '$isoNow' any more. Press Change disc... and pick it (or plug its drive in), then press Start." | Out-Null; return }
    # the Link passthrough edge fix read by Link before the game starts: once per change, after every other check (no
    # Link restart for a start that stops at the disc)
    if (-not (Restart-LinkForEdgeFix)) { return }
    Save-Settings
    $script:pendingRestart = $false
    try { [IO.File]::WriteAllText($statusFile, 'Starting...') } catch { }
    # minimized outside, hidden inside: no console or Windows Terminal window in the taskbar while the game runs (its
    # messages come as boxes, its status in this window -- review 01.11.)
    Start-Process powershell -WindowStyle Minimized -ArgumentList @('-NoProfile', '-WindowStyle', 'Hidden', '-File', "`"$ar\start-ar.ps1`"")
    Update-Status
}
$start.Add_Click({
    if (Is-Active) { Say-Box 'The game is already starting or running (see the line under the buttons). Use Restart to apply new settings, Stop to end it.' 'Information' | Out-Null; return }
    Start-Game
})
$restart.Add_Click({ Stop-Game; if (-not (Is-Active)) { Start-Game } })
$stop.Add_Click({ Stop-Game })

$wifi.Add_Click({
    # the cable's serial: with USB and Wi-Fi both connected a plain "adb shell" failed with "more than one device"
    $usb = @(Adb-Devices -Force | Where-Object { $_ -notmatch ':\d+$' }) | Select-Object -First 1
    if (-not $usb) {
        $m = $(if (Adb-NoAnswer) { 'adb does not answer right now. Unplug the headset''s cable and plug it in again, wait a moment, then press this again.' } else { 'Connect the headset with the USB cable (developer mode and USB debugging on -- see Help), then press this again.' })
        Say-Box $m 'Information' | Out-Null; return
    }
    $ip = ((Adb @('-s', $usb, 'shell', 'ip -f inet addr show wlan0') 3000 -Force) -replace '(?s).*inet (\d+\.\d+\.\d+\.\d+).*', '$1')
    if ($ip -notmatch '^\d+\.\d+\.\d+\.\d+$') { Say-Box 'The headset has no Wi-Fi address. Connect it to your Wi-Fi, then press this again.' 'Information' | Out-Null; return }
    $f.UseWaitCursor = $true
    Adb @('-s', $usb, 'tcpip', '5555') 3000 -Force | Out-Null
    for ($i = 0; $i -lt 8; $i++) { Start-Sleep -Milliseconds 500; [System.Windows.Forms.Application]::DoEvents() }
    $r = Adb @('connect', "${ip}:5555") 8000 -Force   # (an address that does not answer takes a few seconds)
    $f.UseWaitCursor = $false
    if (-not $r) { $r = "No answer from the headset at ${ip}." }
    Say-Box "$r`n`nThe headset details and the boundary option now work over Wi-Fi: you can unplug the cable. After a headset restart, press this once more.`n`n(Air Link itself needs none of this: in the headset Quick Settings > Link > Air Link.)" 'Information' | Out-Null
})
$help.Add_Click({
    $p = Join-Path $ar 'controls-page.ps1'
    if (Test-Path -LiteralPath $p) {
        Start-Process powershell.exe -ArgumentList @('-NoProfile', '-File', "`"$p`"")
    } else {
        $p = Join-Path $ar 'PLAY.txt'; if (-not (Test-Path -LiteralPath $p)) { $p = Join-Path $ar 'README.md' }
        Start-Process notepad.exe -ArgumentList "`"$p`""
    }
})
# Report a problem: what a helper needs, in one ZIP on the desktop -- testers had to find build\ps2xRuntime\logs
# themselves (audit 01.11.)
function Save-Report {
    $zip = Join-Path ([Environment]::GetFolderPath('Desktop')) ("AETHER-AR-report-{0}.zip" -f (Get-Date -Format 'yyyy-MM-dd'))
    $stage = Join-Path $env:TEMP "AETHER-AR-report-$PID"
    Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path $stage | Out-Null
    $logs = Join-Path $root 'build\ps2xRuntime\logs'
    $files = [ordered]@{ 'status.txt' = $statusFile; 'config.json' = $cfgPath; 'install.log' = $installLog; 'setup.log' = (Join-Path $root 'build\setup.log')
                         'bt3.log' = (Join-Path $logs 'bt3.log'); 'bt3.prev.log' = (Join-Path $logs 'bt3.prev.log'); 'ar-error.txt' = $gameErr; 'launcher-error.txt' = $launcherErr
                         'wincrash.txt' = (Join-Path $logs 'wincrash.txt') }   # (the game's own crash record: module, offset, call stack)
    foreach ($name in $files.Keys) {
        $src = $files[$name]; if (-not (Test-Path -LiteralPath $src -PathType Leaf)) { continue }
        # (copied with sharing: the running game keeps bt3.log open for writing)
        try {
            $in = [IO.File]::Open($src, 'Open', 'Read', 'ReadWrite')
            try { $out = [IO.File]::Create((Join-Path $stage $name)); try { $in.CopyTo($out) } finally { $out.Dispose() } } finally { $in.Dispose() }
        } catch { }
    }
    # what this window shows right now
    $os = $(try { (Get-CimInstance Win32_OperatingSystem -ErrorAction Stop | ForEach-Object { "$($_.Caption) $($_.Version)" }) } catch { '' })
    # (the edge fix as Link sees it: the user variable and when Link's server started)
    $e = Edge-State
    $edgeRaw = $(if ($e) { "Link edge variable (user): $(if ($null -eq $e.Value) { 'not set' } else { "'$($e.Value)'" }); set by AETHER AR: $(if ($e.SetAt) { $e.SetAt.ToString('o') } else { 'no' }); OVRServer_x64 started: $(if ($e.ServerStart) { $e.ServerStart.ToString('o') } elseif ($e.Running) { 'running, time unknown' } else { 'not running' }); restart tried: $($e.Tried)" } else { 'Link edge variable: cannot be read' })
    $rr = Rate-State   # ([linkrate] smooth Link over the cable, 1.0.16: the same fields)
    $rateRaw = $(if ($rr) { "Link bitrate variable (user): $(if ($null -eq $rr.Value) { 'not set' } else { "'$($rr.Value)'" }); set by AETHER AR: $(if ($rr.SetAt) { $rr.SetAt.ToString('o') } else { 'no' }); restart tried: $($rr.Tried)" } else { 'Link bitrate variable: cannot be read' })
    $lines = @("AETHER AR $version", "Report made $(Get-Date -Format 'yyyy-MM-dd HH:mm')", "Windows: $os", "OpenXR runtime: $(OpenXR-Runtime)",
               $lblDisc.Text, $lblLink.Text, $lblEdge.Text, $edgeRaw, $rateRaw, $hs.Text, "Status: $($runState.Text)", "Mode: $($mode.Text)", "Quick start: $($quick.Checked)", "Fighter size: $(Size-Name)", "Boundary off: $($bound.Checked)", "Edge fix option: $($edgeFix.Checked)", "Smooth Link option: $($rateFix.Checked)")
    [IO.File]::WriteAllText((Join-Path $stage 'window.txt'), (($lines -join "`r`n") + "`r`n"))
    # [report] the PC around the game (1.0.15: a crash on other graphics cards could not be told apart without them):
    # graphics cards + drivers, processor, memory, the crashes Windows recorded for the game, the headset model and Link's
    # own measurements (picked fields only -- no machine or session ids). Each part on its own: one that fails is said.
    $pc = New-Object System.Collections.Generic.List[string]
    try { foreach ($v in @(Get-CimInstance Win32_VideoController -ErrorAction Stop)) { $pc.Add("Graphics: $($v.Name), driver $($v.DriverVersion)$(if ($v.DriverDate) { ' (' + $v.DriverDate.ToString('yyyy-MM-dd') + ')' })") } } catch { $pc.Add("Graphics: cannot be read ($($_.Exception.Message))") }
    try { foreach ($c in @(Get-CimInstance Win32_Processor -ErrorAction Stop)) { $pc.Add("Processor: $($c.Name.Trim())") } } catch { $pc.Add('Processor: cannot be read') }
    try { $pc.Add(('Memory: {0:0} GB' -f ((Get-CimInstance Win32_ComputerSystem -ErrorAction Stop).TotalPhysicalMemory / 1GB))) } catch { $pc.Add('Memory: cannot be read') }
    try {
        $lg = Get-ChildItem -LiteralPath (Join-Path $env:LOCALAPPDATA 'Oculus') -Filter 'Service_*.txt' -ErrorAction Stop | Sort-Object LastWriteTime -Descending | Select-Object -First 1
        if ($lg) {
            $pc.Add("Link service log: $($lg.Name)")
            $hmd = Select-String -LiteralPath $lg.FullName -Pattern 'product name:' | Select-Object -Last 1
            $pc.Add('Headset: ' + $(if ($hmd) { ($hmd.Line -replace '.*product name:\s*', '').Trim() } else { 'not in the log' }))
            $keys = 'connected_hmd_type', 'transmission_type', 'codec', 'encode_width', 'encode_height', 'network_rtt_ms_p50', 'network_rtt_ms_p99', 'total_network_video_goodput_Mbps', 'num_lost_or_late_pc_presented_frames_with_high_cpu', 'pc_present_late'
            foreach ($s in @(Select-String -LiteralPath $lg.FullName -Pattern 'oculus_pc_xrs_stats_event' | Select-Object -Last 6)) {
                $vals = foreach ($k in $keys) { $m = [regex]::Match($s.Line, "[{ ,]$k=([^,}]*)"); if ($m.Success) { "$k=$($m.Groups[1].Value)" } }
                $pc.Add("Link stats $(($s.Line -split ' ')[1]): $($vals -join ' ')")
            }
        } else { $pc.Add('Link service log: none found') }
    } catch { $pc.Add("Link service log: cannot be read ($($_.Exception.Message))") }
    try {
        $ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'Application Error'; StartTime = (Get-Date).AddDays(-30) } -MaxEvents 400 -ErrorAction Stop | Where-Object { $_.Message -match 'ps2EntryRunner' } | Select-Object -First 5)
        $pc.Add("Windows crash records for the game (last 30 days): $($ev.Count)")
        foreach ($x in $ev) { $pc.Add("--- $($x.TimeCreated.ToString('yyyy-MM-dd HH:mm:ss'))"); $pc.Add(($x.Message -replace "`r", '').Trim()) }
    } catch { $pc.Add('Windows crash records for the game (last 30 days): none') }
    [IO.File]::WriteAllLines((Join-Path $stage 'pc.txt'), [string[]]$pc)
    Remove-Item -LiteralPath $zip -Force -ErrorAction SilentlyContinue
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip)
    Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
    return $zip
}
$report.Add_Click({
    $f.UseWaitCursor = $true; $f.Refresh()
    try { $zip = Save-Report } catch { $f.UseWaitCursor = $false; Say-Box "The report could not be saved: $($_.Exception.Message)" | Out-Null; return }
    $f.UseWaitCursor = $false
    $copied = $false; try { Set-Clipboard -Value 'contact@aether-xr.com' -ErrorAction Stop; $copied = $true } catch { }
    Say-Box "Saved on your desktop:`n$([IO.Path]::GetFileName($zip))`n`nEmail this file to contact@aether-xr.com$(if ($copied) { ' (the address is copied: paste it into your email)' }), with a sentence about what happened.`n`nIt holds AETHER AR's logs and settings and your graphics card -- nothing of your room and nothing of the game." 'Information' | Out-Null
    Start-Process explorer.exe -ArgumentList "/select,`"$zip`""
})

# ---- the state, every 3 s (and right after a click)
function Status-Color($s) {
    if ($s -match '^(Not running|The game has ended|Stopped)') { return $silver }
    if ($s -match '^(Starting|Stopping|Checking|Waiting|Restarting|The game is starting|The headset is there|New settings|The headset session was lost -- starting)') { return $orange }
    if ($s -match '^Playing') { return $green }
    return $salmon   # the game's stop reasons and the start script's boxes
}
function Update-Status {
    # the start script's / the game's line (ar\status.txt)
    $s = ''; $sT = [datetime]::MinValue
    if (Test-Path -LiteralPath $statusFile) { try { $s = [IO.File]::ReadAllText($statusFile).Trim(); $sT = (Get-Item -LiteralPath $statusFile).LastWriteTimeUtc } catch { } }
    $games = @(Game-Procs); $starts = @(Start-Procs); $active = [bool]($games.Count -or $starts.Count)
    if (-not $active -and ($s -eq '' -or $s -match '^(Playing|The game is starting|Waiting|Starting|Stopping|The headset is there)')) { $s = 'Not running. Press Start to play.' }
    # the game's own stop reason (build\ps2xRuntime\ar-error.txt) when it is newer than this line: a start from the
    # headset's Link library, with no start script to pass it on (31.10.). The start script removes the file at each
    # start and says what is in it, which makes status.txt the newer one.
    if (-not $active -and (Test-Path -LiteralPath $gameErr)) {
        $eT = (Get-Item -LiteralPath $gameErr).LastWriteTimeUtc
        if ($eT -gt $sT) { $e = ''; try { $e = (Get-Content -LiteralPath $gameErr -Raw -ErrorAction Stop).Trim() } catch { }; if ($e) { $s = "The game stopped: $e"; $sT = $eT } }
    }
    # yesterday's error is no news: it greeted the player as if it had just happened (audit 01.11.)
    if (-not $active -and $sT -lt [datetime]::UtcNow.AddHours(-2)) { $s = 'Not running. Press Start to play.' }
    # a game started without this window (from the headset's Link library): no start script, the line is older than it
    if ($games.Count -and -not $starts.Count) { try { if ($sT -lt $games[0].StartTime.ToUniversalTime()) { $s = 'Playing -- the game is running. Press Stop in this window when you are done.' } } catch { } }
    if ($script:pendingRestart) { if ($active) { $s = 'New settings apply at the next start -- press Restart.' } else { $script:pendingRestart = $false } }
    if ($script:stopping) { $s = 'Stopping the game ...' }
    # (the timer ticks on while Start waits for Link to come back: this line, not "Not running")
    if ($script:linkRestarting) { $s = 'Restarting the Meta Horizon Link app once for the passthrough edge fix -- a few seconds ...' }
    if ($runState.Text -ne $s) {
        $runState.Text = $s; $runTip.SetToolTip($runState, (($s -replace '(.{1,90})(\s+|$)', "`$1`n").Trim()))
        $h = [Math]::Min(120, [Math]::Max(44, $runState.GetPreferredSize((New-Object System.Drawing.Size(660, 0))).Height))
        if ($runState.Height -ne $h) { $runState.Height = $h; Place-Play; Update-Layout }
    }
    $runState.ForeColor = Status-Color $s
    # the buttons say what can be done now: Start while nothing runs, Stop (or Restart after a change) while it runs
    $busy = [bool]($script:installProc -and -not $script:installProc.HasExited)
    $start.Enabled = -not $active -and -not $busy -and -not $script:stopping -and -not $script:linkRestarting
    $start.Text = $(if ($active) { 'Running...' } else { 'Start' })
    $restart.Enabled = $active -and -not $script:stopping; $stop.Enabled = $active -and -not $script:stopping
    Set-Accent $start (Installed); Set-Accent $restart $script:pendingRestart; Set-Accent $stop (-not $script:pendingRestart)
    $install.Enabled = -not $busy; $repairB.Enabled = -not $busy
    # this window over the game's own PC window while the game runs (it opened over it and hid the status line and
    # Stop -- audit 01.11.), and in front once it has ended, with the result line
    $running = [bool]$games.Count
    if ($f.TopMost -ne $running) { $f.TopMost = $running }
    if ($script:wasRunning -and -not $running -and -not $script:stopping) { $f.Activate() }
    $script:wasRunning = $running
}
$script:wasRunning = $false
function Update-Install {
    if ($script:installProc) {
        if (Test-Path $installLog) { try { $lines = Get-Content $installLog -Tail 12 -ErrorAction Stop; $log.Text = ($lines -join "`r`n"); $log.SelectionStart = $log.Text.Length; $log.ScrollToCaret() } catch {} }
        if ($script:installProc.HasExited) {
            $ok = $script:installProc.ExitCode -eq 0 -and (Installed)
            $script:installFailed = -not $ok; $script:installProc = $null
            if ($ok) { $instState.Text = 'installed -- ready to play'; $instState.ForeColor = $green }
        }
    }
    $what = $(if ($script:repairing) { 'Repair' } else { 'Install' })
    if ($script:installProc) {
        $instState.Text = 'installing ... (the log is below)'; $instState.ForeColor = $orange
        $logHead.Text = "$what running -- 30-60 min the first time, Windows may ask for permission. What it is doing:"; $logHead.ForeColor = $orange
    } elseif ($script:installFailed) {
        if (-not $log.Text -and (Test-Path $installLog)) { try { $log.Text = ((Get-Content $installLog -Tail 12 -ErrorAction Stop) -join "`r`n"); $log.SelectionStart = $log.Text.Length; $log.ScrollToCaret() } catch {} }
        $instState.Text = 'install failed -- see the log below (ar\install.log)'; $instState.ForeColor = $salmon
        $logHead.Text = "$what failed -- the log is below (all of it: ar\install.log). Press $what again, or Report a problem."; $logHead.ForeColor = $salmon
    } elseif (-not (Installed)) { $instState.Text = 'not installed yet'; $instState.ForeColor = $silver }
}
$script:discTick = 0
function Update-Ready {
    $c = Read-Cfg
    $lblInst.Text = "Installed: $title in $root"; $readyTip.SetToolTip($lblInst, $root)
    # the disc every 15 s (a disconnected network path can take seconds to answer)
    if ($script:discTick % 5 -eq 0) {
        $isoP = "$(if ($c) { $c.iso })"; $name = $(try { [IO.Path]::GetFileName($isoP) } catch { $isoP })
        if ($isoP -and (Test-Path -LiteralPath $isoP -PathType Leaf)) { $lblDisc.Text = "Game disc: $name -- OK"; $lblDisc.ForeColor = $green }
        elseif ($isoP) { $lblDisc.Text = "Game disc: $name is missing (moved, deleted or its drive unplugged) -- plug it in or press Change disc..."; $lblDisc.ForeColor = $salmon }
        else { $lblDisc.Text = 'Game disc: none chosen -- press Change disc...'; $lblDisc.ForeColor = $salmon }
        $readyTip.SetToolTip($lblDisc, $isoP)
    }
    $script:discTick++
    # the PC's Link app: the OpenXR runtime, its service, the Beta settings (Link-Problems)
    $todo = @(); $rt = OpenXR-Runtime
    if (-not $rt) { $todo += 'not found -- install it (meta.com/quest/setup), then make it the OpenXR runtime' }
    else {
        if ($rt -notmatch 'oculus|meta') { $todo += 'make it the OpenXR runtime (Settings > General > OpenXR Runtime > Set Meta Horizon Link as active)' }
        $lp = Link-Problems ($mode.SelectedIndex -eq 0)
        if ($lp.NotRunning) { $todo += 'not running -- open it' }
        if ($lp.Off.Count) { $todo += "Settings > Beta > turn on $(($lp.Off | ForEach-Object { "'$_'" }) -join ', ')" }
    }
    $lblLink.Text = 'Meta Horizon Link app (formerly Meta Quest Link) on this PC: ' + $(if ($todo.Count) { $todo -join '; ' } else { 'ready' })
    $lblLink.ForeColor = $(if ($todo.Count) { $salmon } else { $green })
    Update-EdgeLine   # (the Link passthrough edge fix, under the Link line)
    # a longer line (what to do) wraps: the lines as tall as their text, the row as tall as all three
    $hD = [Math]::Max(22, $lblDisc.GetPreferredSize((New-Object System.Drawing.Size(660, 0))).Height)
    $hL = [Math]::Max(22, $lblLink.GetPreferredSize((New-Object System.Drawing.Size(660, 0))).Height)
    $hE = [Math]::Max(22, $lblEdge.GetPreferredSize((New-Object System.Drawing.Size(660, 0))).Height)
    if ($lblDisc.Height -ne $hD -or $lblLink.Height -ne $hL -or $lblEdge.Height -ne $hE) {
        $lblDisc.Height = $hD; $lblLink.Top = $lblDisc.Bottom + 2; $lblLink.Height = $hL
        $lblEdge.Top = $lblLink.Bottom + 2; $lblEdge.Height = $hE; $pReady.Height = $lblEdge.Bottom + 8
    }
}
function Update-Headset {
    # optional: adb sees the headset only with developer mode + USB debugging (most players: no) -- said as optional,
    # not as a fault before the first start (audit 01.11.)
    $none = 'Headset details: not available (optional, needs USB debugging) -- the game works without it.'
    # at most ~3 s of this window's thread per tick: every call gets only what is left of that (01.11.: adb froze it)
    $t0 = [datetime]::UtcNow
    $devs = @(); $all = @()
    if (Find-Adb) { $all = @((Adb @('devices') 3000) -split "`n"); $devs = @($all | Where-Object { $_ -match "`tdevice$" } | ForEach-Object { ($_ -split "`t")[0] }) }
    if (Adb-NoAnswer) {
        $bound.Enabled = $false; $bound.Text = "$boundText (adb does not answer right now)"
        $hs.ForeColor = $silver; $hs.Text = 'Headset details: no answer from adb right now -- trying again shortly (optional, the game works without it).'
        return
    }
    $bound.Enabled = [bool]$devs.Count
    $bound.Text = $(if ($devs.Count) { $boundText } else { "$boundText (not available: needs developer mode / USB debugging, see Help)" })
    if (-not $devs.Count) {
        $hs.ForeColor = $silver
        $hs.Text = $(if ($all -match "`tunauthorized") { 'Headset details: put the headset on and allow USB debugging there ("Always allow") -- optional, the game works without it.' } else { $none })
        $script:hsSerial = ''; return
    }
    $serial = ($devs | Where-Object { $_ -match ':\d+$' } | Select-Object -First 1); if (-not $serial) { $serial = $devs[0] }
    # the details (three more calls) every second tick, or at once for a headset just seen
    $script:hsTick++
    if ($serial -eq $script:hsSerial -and $script:hsTick % 2) { return }
    $ask = { param($cmd) $ms = [int](3000 - ([datetime]::UtcNow - $t0).TotalMilliseconds); if ($ms -lt 300) { return $null }; $r = Adb @('-s', $serial, 'shell', $cmd) $ms; if (Adb-NoAnswer) { return $null }; return $r }
    $awake = & $ask 'dumpsys power | grep mWakefulness='; if ($null -eq $awake) { return }
    $link = & $ask 'pidof com.oculus.xrstreamingclient com.meta.pclinkservice.server'; if ($null -eq $link) { return }   # (renamed by a Quest update, 31.10.)
    $bat = & $ask 'dumpsys battery | grep " level"'; if ($null -eq $bat) { return }
    $awake = $awake -match 'Awake'; $link = "$link".Trim(); $bat = "$bat" -replace '\D', ''
    $low = $bat -match '^\d+$' -and [int]$bat -lt 20
    $hs.Text = "Headset: $(if ($serial -match ':') { 'over Wi-Fi' } else { 'on the cable' }), $(if ($awake) { 'in use' } else { 'asleep (put it on)' }), $(if ($link) { 'Link running' } else { 'Link not started' }), battery $bat %$(if ($low) { ' -- charge the headset' })"
    $hs.ForeColor = $(if ($low) { $salmon } else { $white })
    $script:hsSerial = $serial
}
$script:hsTick = 0; $script:hsSerial = ''
# the rows the state needs, one under the other; the window as tall as they are, or as the screen (then it scrolls --
# a 1080p screen at 150 % or a 768p laptop cut off the bottom rows, release audit 31.10.)
function Fit-Window([int]$need) {
    $wa = $(if ($f.Visible) { [System.Windows.Forms.Screen]::FromControl($f).WorkingArea } else { [System.Windows.Forms.Screen]::FromPoint([System.Windows.Forms.Cursor]::Position).WorkingArea })
    $chrome = $f.Height - $f.ClientSize.Height
    if ($need + $chrome -gt $wa.Height) {
        # (wider by the scroll bar, so no sideways one)
        $sz = New-Object System.Drawing.Size(($W + [System.Windows.Forms.SystemInformation]::VerticalScrollBarWidth), ($wa.Height - $chrome))
        if (-not $f.AutoScroll) { $f.AutoScroll = $true }
    } else {
        $sz = New-Object System.Drawing.Size($W, $need)
        if ($f.AutoScroll) { $f.AutoScrollPosition = New-Object System.Drawing.Point(0, 0); $f.AutoScroll = $false }
    }
    if ($f.ClientSize -ne $sz) { $f.ClientSize = $sz }
    if ($f.Visible -and $f.Bottom -gt $wa.Bottom) { $f.Top = [Math]::Max($wa.Top, $wa.Bottom - $f.Height) }
}
function Update-Layout {
    $busy = [bool]($script:installProc -and -not $script:installProc.HasExited)
    $inst = [bool](Installed) -or ($busy -and $script:repairing)   # (a repair may remove the old .exe: no jump to 1-2-3)
    $playHead.Text = $(if ($inst) { 'Play' } else { '3  Play' })
    $rows = @(@($pHead, $true), @($pIso, (-not $inst)), @($pInst, (-not $inst)), @($pReady, $inst), @($pLog, ($busy -or $script:installFailed)),
              @($pPlay, $true), @($pBottom, $true), @($pOpts, $script:optsOpen))
    $need = 8; foreach ($r in $rows) { if ($r[1]) { $need += $r[0].Height } }
    Fit-Window $need
    $y = $f.AutoScrollPosition.Y
    foreach ($r in $rows) { $r[0].Visible = $r[1]; if ($r[1]) { $r[0].Top = $y; $y += $r[0].Height } }
}
function Do-Tick {
    Sync-SizeFromGame   # [arresize] a size chosen in the headset: the list follows
    Update-Status
    Update-Install
    if (Installed) { Update-Ready }
    Update-Layout
    Update-Headset
}
$t = New-Object System.Windows.Forms.Timer; $t.Interval = 3000
$t.Add_Tick({ Do-Tick })
$t.Start()
$f.Add_Shown({
    Save-Settings
    Do-Tick
    if ($env:DBAR_SNAPSHOT) {   # (QA: the window as it shows on screen -- on a second screen if there is one -- as a PNG,
        # then closed; DrawToBitmap left the drop-down lists empty)
        $scr = [System.Windows.Forms.Screen]::AllScreens | Where-Object { -not $_.Primary } | Select-Object -First 1
        if ($scr) { $f.Location = $scr.WorkingArea.Location }
        if ($env:DBAR_SNAPSHOT_OPTIONS -eq '1') { $optBtn.PerformClick() }
        $snap = New-Object System.Windows.Forms.Timer; $snap.Interval = 1500
        $snap.Add_Tick({
            param($timer)   # (the timer itself: $snap is a variable of the Shown handler, not seen here)
            $timer.Stop(); $f.Activate(); $f.Refresh()
            $bmp = New-Object System.Drawing.Bitmap($f.Width, $f.Height); $g = [System.Drawing.Graphics]::FromImage($bmp)
            $g.CopyFromScreen($f.Location, [System.Drawing.Point]::Empty, $f.Size); $g.Dispose()
            $bmp.Save($env:DBAR_SNAPSHOT); $f.Close()
        })
        $snap.Start()
    }
})
Save-Settings; Update-HowTo
Apply-EdgeFix   # (the Link passthrough edge fix on when it is missing -- an install from before 1.0.14, or removed since)
if (Installed) { Update-Ready }
Update-Install; Update-Layout
try { $f.ActiveControl = $(if (Installed) { $start } else { $browse }) } catch { }
[void]$f.ShowDialog()
$t.Stop()
try { if ($lock) { $lock.ReleaseMutex() } } catch { }
} catch {
    $m = "$($_.Exception.Message)"
    try { [IO.File]::WriteAllText($launcherErr, "AETHER AR could not open: $m`r`n$($_.ScriptStackTrace)") } catch { }
    Say-Box "AETHER AR could not open:`n`n$m`n`n(The details are in ar\launcher-error.txt in the AETHER AR folder.)" 'Error' | Out-Null
    exit 1
}
