# AETHER AR -- start the game in the headset (Meta Quest over Link / Air Link, passthrough).
#   start-ar.ps1           the room mode: 20 cm fighters fight in your room, your walls and furniture block them
#   start-ar.ps1 -Screen   the screen mode: the whole game on a floating screen (no room), e.g. for the story
# Settings come from ar\config.json (written by install.ps1, changed in the launcher window): the ISO, adb, the mode,
# the room source, boundary, quick start.
# What it is doing goes to ar\status.txt (one line; the AETHER AR window shows it -- this script runs minimized), and
# whatever needs the player goes into a message box, never only into this window (release audit 31.10.).
param([switch]$Screen, [switch]$ScanNow)   # -ScanNow: the room scan even when its option is off ([artile] the game's "change room" from a tile start)
$ErrorActionPreference = 'Continue'   # adb notes on stderr must not end the script
$ar = $PSScriptRoot
$root = Split-Path -Parent $ar
$env:ADB_MDNS = '0'   # no mDNS in an adb server started here: no Windows Firewall question (see AetherAR.ps1)
$statusFile = Join-Path $ar 'status.txt'
# [arstartlog] everything this script says goes to ar\logs\start-ar.log (the previous run: start-ar.prev.log). It runs in
# a hidden console, and 27.11. a Start ended within half a minute without a word and without the game -- nothing was
# left to show where. Errors are written there too.
try {
    $logDir = Join-Path $ar 'logs'
    New-Item -ItemType Directory -Force -Path $logDir | Out-Null
    $startLog = Join-Path $logDir 'start-ar.log'
    if (Test-Path -LiteralPath $startLog) { Move-Item -LiteralPath $startLog -Destination (Join-Path $logDir 'start-ar.prev.log') -Force -ErrorAction SilentlyContinue }
    Start-Transcript -LiteralPath $startLog -Force | Out-Null
    Write-Host "[start-ar] started $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), PID $PID, args: $($args -join ' ') screen=$Screen"
} catch { }
trap { Write-Host "[start-ar] ERROR: $($_.Exception.Message) at line $($_.InvocationInfo.ScriptLineNumber): $($_.InvocationInfo.Line.Trim())"; continue }
# (not "closing this ends the game": the game is a window of its own -- release audit 31.10.)
$Host.UI.RawUI.WindowTitle = 'AETHER AR -- start script (use Stop in the AETHER AR window)'
function Status($m) {
    Write-Host "[start-ar] $(Get-Date -Format 'HH:mm:ss') $m"
    try { [IO.File]::WriteAllText($statusFile, $m) } catch { Write-Host "[start-ar] could not write the status line: $($_.Exception.Message)" }
}
function Tell($m, $icon = 'Information') {
    Status $m
    Add-Type -AssemblyName System.Windows.Forms
    $owner = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true; ShowInTaskbar = $false }
    [void][System.Windows.Forms.MessageBox]::Show($owner, $m, 'AETHER AR', 'OK', $icon)
    $owner.Dispose()
}

# one start at a time: a second Start (or a second launcher window) would run two games on one headset and one save
$mutex = New-Object System.Threading.Mutex($false, 'Local\AetherAR-start')
$owned = $false
# (abandoned = the start script before was killed by Stop / Restart: the lock is this one's now)
try { $owned = $mutex.WaitOne(0) } catch [System.Threading.AbandonedMutexException] { $owned = $true }
# said, not a silent exit (release audit 31.10.); the window keeps this line (it maps only its own stale lines to
# "Not running")
if (-not $owned) { Status 'AETHER AR is already starting or running in another window -- press Stop there (or close its message) first.'; exit 3 }

$cfgPath = Join-Path $ar 'config.json'
# (the AETHER AR window shows Install in this state -- Repair only once it is installed)
if (-not (Test-Path $cfgPath)) { Tell "AETHER AR is not installed yet. Press Install in the AETHER AR window (or run 'Install AETHER AR.cmd' from the AETHER AR package again -- download the ZIP again if you deleted it)." 'Warning'; exit 1 }
$cfg = Get-Content $cfgPath -Raw | ConvertFrom-Json
function Opt($name, $default) { if ($cfg.PSObject.Properties.Name -contains $name -and $null -ne $cfg.$name -and "$($cfg.$name)" -ne '') { return $cfg.$name }; return $default }
if (-not $Screen -and (Opt 'mode' 'room') -eq 'screen') { $Screen = $true }   # (an old config's 'portal' = the room mode)
$quickStart = [bool](Opt 'quickStart' $true)
$boundaryOff = [bool](Opt 'boundaryOff' $false)
$useScan = (Opt 'roomSource' 'quest') -eq 'scan'
# [aroutdoor] Outdoor mode: no Space Setup room -- the game makes a play area of its own on the Quest's floor. The Quest's
# boundary is never paused in this mode (the player walks around in the open; the play area's edges are not a boundary)
$outdoor = (-not $Screen) -and (Opt 'mode' 'room') -eq 'outdoor'
if ($outdoor) { $boundaryOff = $false; $useScan = $false }
$exeDir = Join-Path $root 'build\ps2xRuntime'
$exe = Join-Path $exeDir 'ps2EntryRunner.exe'
$elf = Join-Path $root 'games\bt3\work\SLUS_216.78'
foreach ($f in @($exe, $elf)) { if (-not (Test-Path $f)) { Tell "The game is not built completely ($f is missing). Press Install in the AETHER AR window to build it again (or run 'Install AETHER AR.cmd' from the AETHER AR package again -- download the ZIP again if you deleted it)." 'Warning'; exit 1 } }
# (-LiteralPath: [ ] in a file name are no wildcards -- release audit 31.10.)
if (-not $cfg.iso -or -not (Test-Path -LiteralPath $cfg.iso -PathType Leaf)) { Tell "Your ISO is not at '$($cfg.iso)' any more. In the AETHER AR window press Change disc... and pick it (or plug its drive in), then press Start." 'Warning'; exit 1 }
if ($useScan -and -not ($cfg.roomScan -and (Test-Path -LiteralPath $cfg.roomScan -PathType Leaf))) { Tell "The detailed room scan '$($cfg.roomScan)' is not there. Choose Room: Quest room in the AETHER AR window." 'Warning'; exit 1 }

# adb (optional): wait for an awake headset in Link, pause the room boundary while the game runs.
# A real adb.exe only: not in the temp folder, no file description (Google ships none; a dummy adb.exe -- ping.exe,
# "TCP/IP Ping Command" -- has one). The same choice as the AETHER AR window's Find-Adb.
function Is-RealAdb($p) {
    if (-not $p -or -not (Test-Path -LiteralPath $p -PathType Leaf)) { return $false }
    foreach ($tmp in @([IO.Path]::GetTempPath(), $env:TEMP)) { if ($tmp -and $p.StartsWith($tmp.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) { return $false } }
    try { return -not [Diagnostics.FileVersionInfo]::GetVersionInfo($p).FileDescription } catch { return $false }
}
function Find-Adb {
    # the adb server that already runs first (another version would restart it and cut off every other program using
    # it); ours (config / ar\platform-tools) before any other
    $own = @(@("$($cfg.adb)", (Join-Path $ar 'platform-tools\adb.exe')) | Where-Object { $_ })
    $run = @(Get-Process adb -ErrorAction SilentlyContinue | Where-Object { $_.Path } | ForEach-Object { $_.Path } | Select-Object -Unique)
    foreach ($p in $run) { if ($own -contains $p -and (Is-RealAdb $p)) { return $p } }
    foreach ($p in $run) { if (Is-RealAdb $p) { return $p } }
    foreach ($p in $own) { if (Is-RealAdb $p) { return $p } }
    return $null
}
# every adb call hidden and with a time limit: its output, or $null when it did not answer (then killed). A hung adb
# server or a stalled Wi-Fi connection held the start for good (01.11.)
function Adb([string[]]$a, [int]$ms = 3000) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo($adb)
    $psi.Arguments = (@($a | ForEach-Object { if ($_ -eq '' -or $_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ } })) -join ' '
    $psi.UseShellExecute = $false; $psi.CreateNoWindow = $true; $psi.RedirectStandardOutput = $true; $psi.RedirectStandardError = $true
    $p = $null
    try {
        $p = [System.Diagnostics.Process]::Start($psi)
        $out = $p.StandardOutput.ReadToEndAsync(); $null = $p.StandardError.ReadToEndAsync()
        if (-not $p.WaitForExit($ms)) { try { $p.Kill() } catch { }; Write-Host "[start-ar] adb $($a -join ' '): no answer in $ms ms"; return $null }
        if (-not $out.Wait(1000)) { return '' }   # (a server it started that holds the pipe: never waited for)
        return (@($out.Result -split "`r?`n") | Where-Object { $_ -ne '' }) -join "`n"
    } catch { return '' } finally { if ($p) { $p.Dispose() } }
}
$adb = Find-Adb
$haveAdb = [bool]$adb
if ($haveAdb) {
    $null = Adb @('start-server') 8000   # (starting the server takes a few seconds)
    $all = Adb @('devices')
    if ($null -eq $all) { Write-Host "[start-ar] adb does not answer -- going on without it"; $haveAdb = $false; $all = '' }
    $devs = @(($all -split "`n") | Where-Object { $_ -match "`tdevice$" } | ForEach-Object { ($_ -split "`t")[0] })
    # USB and Wi-Fi (adb tcpip) at once: one serial -- Wi-Fi first, it stays when the cable comes out
    $wifi = $devs | Where-Object { $_ -match ':\d+$' } | Select-Object -First 1
    if ($wifi) { $env:ANDROID_SERIAL = $wifi } elseif ($devs) { $env:ANDROID_SERIAL = @($devs)[0] }
    if ($haveAdb -and -not $devs) { Write-Host "[start-ar] adb sees no headset (USB debugging off?) -- the game waits for the headset itself"; $haveAdb = $false }
}
# the boundary back on before anything else: left paused by an earlier run (its window closed), the room never loads
if ($haveAdb) { $null = Adb @('shell', 'setprop debug.oculus.guardian_pause 0') }
function Wait-Headset([int]$tries) {
    if (-not $haveAdb) { return }
    $said = $false
    for ($i = 0; $i -lt $tries; $i++) {
        $power = Adb @('shell', 'dumpsys power | grep mWakefulness=')
        # the Link app on the headset: com.oculus.xrstreamingclient, since a Quest update (31.10.) com.meta.pclinkservice.server
        $link = $(if ($null -ne $power) { Adb @('shell', 'pidof com.oculus.xrstreamingclient com.meta.pclinkservice.server') })
        # (adb stopped answering: the game starts now and waits for the headset itself, with its own message)
        if ($null -eq $power -or $null -eq $link) { $script:haveAdb = $false; return }
        if (($power -match 'Awake') -and "$link".Trim()) { return }
        if (-not $said) { Status 'Waiting for the headset: put it on and start Link in it (Quick Settings > Link, or Air Link). Still waiting with the headset on? Turn on the light -- the headset cannot track in the dark.'; $said = $true }
        Start-Sleep 2
    }
    # (no word from adb for long: the game starts anyway and waits for the headset itself, with its own message)
}
# [arscan] the room scanned anew before the game (Room mode, adb, the option on): the headset app ar\roomscan asks the
# Quest for Space Setup with its automatic mesh scan -- what SM64-Quest-3 does at its start; the PC game cannot ask over
# Link (no XR_FB_scene_capture there). Done when the Quest's own guardian says "room capture ended": Space Setup closes
# the app 2 s after it opens (23.11.), so the app itself is no sign. The game then reads the fresh room over Link.
$scanFirst = [bool](Opt 'scanBeforePlay' $true)
$scanApk = Join-Path $ar 'roomscan\aether-roomscan.apk'
# [arlinkback] the scan has to end Link (Space Setup is an app of its own), and nothing told the player to turn Link on
# again: 27.11. the game sat "waiting for Link" for two minutes after a finished scan, and it looked like a connection
# problem. So, once the scan is done: Link's own connect screen is opened in the headset (the action the Quest's
# Quick Settings use, com.meta.link.MANAGE_LINK_CONNECTION -- seen in its log 27.11.), Link's streaming is waited for
# 20 s, and if it does not come the window says plainly to turn Link on. A Quest that refuses the action: the same plain
# message -- never worse than before.
function Link-Streaming {
    # Link's streaming part runs (not only its service): the new client process, or the old one (before 31.10.)
    $p = Adb @('shell', 'pidof com.meta.pclinkservice.server:xrstreaming com.oculus.xrstreamingclient') 3000
    return [bool]("$p".Trim())
}
function Resume-Link {
    if (Link-Streaming) { Write-Host '[start-ar] Link is streaming already'; return }
    $opened = $false
    foreach ($cmd in @('am start -a com.meta.link.MANAGE_LINK_CONNECTION -p com.meta.pclinkservice.server',
                       'am start -n com.meta.pclinkservice.server/com.meta.linkservice.disco.ui.LinkActivity')) {
        $r = "$(Adb @('shell', $cmd) 6000)"
        Write-Host "[start-ar] Link connect screen ($cmd): $($r -replace '\s+', ' ')"
        if ($r -match 'Starting:' -and $r -notmatch 'Error|does not exist|Exception|Permission Denial') { $opened = $true; break }
    }
    if ($opened) { Status 'Room scan done -- Link opens in the headset now. If it asks, choose Launch (or Continue) there.' }
    for ($i = 0; $i -lt 10; $i++) {
        Start-Sleep 2
        if (Link-Streaming) { Write-Host "[start-ar] Link is back after the scan ($(2 * ($i + 1)) s)"; return }
    }
    Write-Host "[start-ar] Link did not come back by itself within 20 s (connect screen $(if ($opened) { 'opened' } else { 'could not be opened' }))"
    Status 'Room scan done -- now turn Link back on in the headset: Quick Settings > Link (or Air Link). The game starts when Link is on.'
}
function Run-RoomScan {
    $pkg = 'com.aether.roomscan'
    if (-not ((Adb @('shell', "pm list packages $pkg")) -match "package:$pkg")) {
        if (-not (Test-Path -LiteralPath $scanApk)) { Write-Host "[start-ar] room scan: $scanApk is missing -- skipped"; return }
        Status 'Room scan: putting the AETHER Room Scan app on the headset ...'
        $r = Adb @('install', '-r', $scanApk) 120000
        if (-not ("$r" -match 'Success')) { Write-Host "[start-ar] room scan: install failed ($r) -- skipped"; return }
    }
    $null = Adb @('shell', "pm grant $pkg com.oculus.permission.USE_SCENE")   # (a runtime permission: given here, no prompt in the headset)
    $null = Adb @('logcat', '-c')
    $null = Adb @('shell', "am start -n $pkg/android.app.NativeActivity")
    Status 'Room scan: put the headset on -- Space Setup opens by itself. Scan the room you are in and finish it. (Link stops while it runs; AETHER opens it again when the scan is done.)'
    $t0 = Get-Date; $started = $false
    while (((Get-Date) - $t0).TotalMinutes -lt 15) {
        Start-Sleep 2
        # (by the text, not the tag: the guardian's tags are its own; the Quest's log is busy and rolls over in minutes,
        # so it is read every 2 s from the clear above)
        $log = "$(Adb @('logcat', '-d', '-e', 'Broadcast Signal roomCapture|AetherRoomScan|RESULT ') 5000)"
        if ($log -match 'Broadcast Signal roomCaptureStarted') { if (-not $started) { Write-Host '[start-ar] room scan: Space Setup is open' }; $started = $true }
        if ($started -and $log -match 'Broadcast Signal roomCaptureEnded') { Write-Host '[start-ar] room scan: done'; Resume-Link; return }
        if (-not $started -and $log -match 'RESULT failed ([^\r\n]*)') { Write-Host "[start-ar] room scan: the app says: $($Matches[1]) -- going on with the room the headset has"; return }
        if ($null -eq (Adb @('get-state'))) { Write-Host '[start-ar] room scan: adb lost the headset -- going on'; return }
    }
    Write-Host '[start-ar] room scan: no end within 15 minutes -- going on'
}
if ($haveAdb -and ($scanFirst -or $ScanNow) -and -not $Screen -and -not $useScan -and -not $outdoor) { Run-RoomScan }
elseif ($ScanNow) { Status 'To change the room: in the headset open Settings > Physical space > Space setup and set up the room you are in (AETHER could not reach the headset over USB to open it). The game starts again when Link is on.' }
Wait-Headset 180

$vars = [ordered]@{
    PS2X_ELF = $elf; PS2X_CD_IMAGE = $cfg.iso
    PS2X_SEAMVK = '1'; PS2X_VK_NATIVE = '1'; PS2X_SEAMVK_SCALE = '3'
    # Quest visual A/B: serialize GS kicks and CPU-decode smaller indexed textures together.
    PS2X_ASYNC_KICK = '0'
    PS2X_SEAMVK_GPUDECODE_MIN = '65536'
    PS2X_AR_XR = '1'
    PS2X_AUDIO_DEVICE = 'Oculus Virtual Audio'   # the game's sound into the headset
}
if ($quickStart) {   # no intro: 8x boot, START (+ CROSS on the movie) tapped through logos, movie and title -- and no
                     # further: the player picks New Game / Continue and answers the memory card questions (Manuel
                     # 10.11.: the mod must not go past that list; it used to jump straight into the duel menu)
    # (no PS2X_FORCE_SKIP: it holds START+CROSS while the movie flag is on, and that flag outlives a skipped movie --
    # it pushed through the title and the list; AUTOTITLE=2 skips the movie itself and stops at the title)
    $vars.PS2X_AUTOTITLE = '2'; $vars.PS2X_TURBO = '8'
}
# the room: the headset's own room (Space Setup, over Link) unless the detailed scan is chosen (a developer option)
if ($useScan) { $vars.PS2X_AR_SCAN = $cfg.roomScan; if ($cfg.roomWallScan -and (Test-Path -LiteralPath $cfg.roomWallScan -PathType Leaf)) { $vars.PS2X_AR_WALLSCAN = $cfg.roomWallScan } }
else { $vars.PS2X_AR_SCAN = 'none' }
if ($Screen) { $vars.PS2X_AR_SCREEN = '1' }
if ($outdoor) { $vars.PS2X_AR_OUTDOOR = '1' }
# [arsize] the fighters' size from the AETHER AR window (cm; 20 = the classic desk figure). The game takes game units per
# metre: a fighter is ~11.8 units tall, so units/m = 1180 / cm. Written with a '.' whatever the PC's language (the game
# reads it with atof). Room mode only: the screen mode shows the PS2's own picture.
$fighterCm = 20
try { $fighterCm = [int](Opt 'fighterSize' 20) } catch { }
if (@(20, 25, 30, 40, 50, 60, 75, 90, 105, 120, 150, 180) -notcontains $fighterCm) { $fighterCm = 20 }   # (the window's slider steps)
if (-not $Screen -and $fighterCm -ne 20) {
    $vars.PS2X_AR_UNITS_PER_M = [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:0.##}', 1180.0 / $fighterCm)
}
foreach ($k in @('PS2X_AR_SCAN', 'PS2X_AR_WALLSCAN', 'PS2X_AR_UNITS_PER_M', 'PS2X_AR_SCREEN', 'PS2X_AR_OUTDOOR', 'PS2X_FORCE_SKIP', 'PS2X_AUTOTITLE', 'PS2X_TURBO', 'PS2X_MENU_JUMP', 'PS2X_MENU_AUTO')) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
Write-Host ("[start-ar] mode: {0}, room: {1}, quick start: {2}, boundary off: {3}, fighter size: {4} cm" -f $(if ($Screen) { 'screen' } elseif ($outdoor) { 'outdoor' } else { 'room' }), $(if ($outdoor) { 'play area (no room)' } elseif ($vars.PS2X_AR_SCAN -ne 'none') { 'detailed scan' } else { 'Quest room' }), $quickStart, $boundaryOff, $fighterCm)
foreach ($k in $vars.Keys) { Set-Item "Env:$k" $vars[$k] }
# the game's own PC window small (640 x 360, not 1280 x 720): it opened over the AETHER AR window and hid its status
# line and Stop (audit 01.11.; the headset's picture does not depend on it). This process only, not in ar.env; a size
# set by hand still wins.
if (-not $env:PS2X_WINDOW_W) { $env:PS2X_WINDOW_W = '640' }
if (-not $env:PS2X_WINDOW_H) { $env:PS2X_WINDOW_H = '360' }
# the same for a start from the headset's Link app library (the runner reads savedata\ar.env)
New-Item -ItemType Directory -Force (Join-Path $exeDir 'savedata') | Out-Null
# -Encoding Default (the PC's ANSI code page), not ascii: the runner reads the bytes as they are (ifstream, _putenv_s)
# and opens paths with narrow fopen, i.e. as ANSI -- non-ASCII profile paths used to be corrupted (31.10.)
# (no byte-order mark: with Windows' "UTF-8 for worldwide language support" the Default encoding is UTF-8 WITH one, and
# the runner then read "\xEF\xBB\xBFPS2X_ELF" -- review 31.10.)
# [artile] where adb is, for a game started from the headset's tile (no start script): its "change room" opens the AETHER
# Room Scan on the headset with it
if ($adb) { $vars.AETHER_ADB = $adb }
$envEnc = [Text.Encoding]::Default; if ($envEnc.CodePage -eq 65001) { $envEnc = New-Object Text.UTF8Encoding($false) }
[IO.File]::WriteAllLines((Join-Path $exeDir 'savedata\ar.env'), [string[]]@($vars.Keys | ForEach-Object { "$_=$($vars[$_])" }), $envEnc)
# this process only, not in $vars / ar.env: the game shows its own error box unless this PID is a live process, i.e.
# unless this script is there to Tell it (a PID, not '1': a dead start script cannot tell anything)
$env:AETHER_AR_LAUNCHER = "$PID"

$flag = Join-Path $exeDir 'ar-restart.flag'; $rescan = Join-Path $exeDir 'ar-rescan.flag'; $ready = Join-Path $exeDir 'ar-layout.ready'
$errFile = Join-Path $exeDir 'ar-error.txt'; $gameStatus = Join-Path $exeDir 'ar-status.txt'
# [arresize] a size request / report left by an earlier run: gone (this run starts at the window's size)
Remove-Item (Join-Path $exeDir 'ar-size.request'), (Join-Path $exeDir 'ar-size.current') -ErrorAction SilentlyContinue
try {
    for ($run = 1; $run -le 20; $run++) {
        Remove-Item $flag, $rescan, $ready, $errFile, $gameStatus -ErrorAction SilentlyContinue
        if ($run -gt 1) { Wait-Headset 300 }
        Status 'The game is starting (the first start shows the memory card check and the logos for about 25 seconds).'
        # not started (an antivirus / Smart App Control blocking the fresh exe): said. A blocked Start-Process throws, and
        # inside this try it ended the whole loop without a word (release audit 31.10.) -- caught here; the finally still
        # frees the lock and the boundary.
        $p = $null; $why = ''
        try { $p = Start-Process -FilePath $exe -WorkingDirectory $exeDir -PassThru -ArgumentList "`"$elf`"" -ErrorAction Stop } catch { $why = $_.Exception.Message }
        if (-not $p) { Tell "Windows did not start the game ($exe): $why -- is it blocked by your antivirus? Allow it, then press Start." 'Warning'; exit 1 }
        $null = $p.Handle   # (kept now: without it Windows PowerShell reports no exit code once the process is gone)
        $lastGame = ''; $playing = $false; $t0 = Get-Date; $closeWarning = $false
        while (-not $p.HasExited) {
            Start-Sleep 1
            # what the game says while it waits (for the headset): passed on to the window
            if (Test-Path $gameStatus) {
                $g = (Get-Content $gameStatus -Raw -ErrorAction SilentlyContinue)
                if ($g -and $g -ne $lastGame) { $lastGame = $g; $playing = $false; Status $g.Trim() }
            }
            if ((Test-Path $ready) -and $haveAdb -and $boundaryOff) {
                # the room is read (Space Setup located): the boundary may go now -- paused earlier, the room never loads
                $null = Adb @('shell', 'setprop debug.oculus.guardian_pause 1')
                Remove-Item $ready -ErrorAction SilentlyContinue
                Write-Host "[start-ar] room boundary paused"
            }
            # running for 40 s without a stop, or the room read: it plays
            if (-not $playing -and -not (Test-Path $errFile) -and ($lastGame -notlike 'Waiting*') -and ((Test-Path $ready) -or ((Get-Date) - $t0).TotalSeconds -gt 40)) { $playing = $true; Status 'Playing -- have fun. Press Stop in the AETHER AR window when you are done.' }
            if ((Test-Path $flag) -or (Test-Path $rescan)) {
                for ($i = 0; $i -lt 8 -and -not $p.HasExited; $i++) { Start-Sleep 1 }
                # (the game writes these flags only after its headset session is closed, so ending it now is safe -- a
                # kill with the session still open is what left unkillable processes, 15.11.)
                if (-not $p.HasExited) {
                    Write-Host '[start-ar] the game did not leave 8 s after its flag -- ending it'
                    Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
                    for ($i = 0; $i -lt 5 -and -not $p.HasExited; $i++) { Start-Sleep 1 }
                    if (-not $p.HasExited -and -not $closeWarning) {
                        Status 'The game did not close even when forced. Restart the Meta Horizon Link app on this PC (or Windows) before the next Start.'
                        $closeWarning = $true
                    }
                }
            }
        }
        $p.Refresh(); $code = $p.ExitCode
        if ($haveAdb) { $null = Adb @('shell', 'setprop debug.oculus.guardian_pause 0') }
        if ($code -eq 44 -or (Test-Path $errFile)) {
            # [arfail] the game stopped with something the player has to do (no headset, Link settings, no room)
            $why = if (Test-Path $errFile) { (Get-Content $errFile -Raw).Trim() } else { 'The game could not reach the headset or the room.' }
            Tell $why 'Warning'
            exit 0
        }
        if (Test-Path $rescan) {
            # the in-game "read the room again" (menu button held 3 s): [artile] the room scan right here, Link back, the game
            # again with the new room -- the same as a start from the headset's tile does it. Without adb: said, as before.
            if ($haveAdb -and -not $useScan) {
                Status 'Changing the room: the room scan opens in the headset -- scan the room you are in and finish it.'
                Run-RoomScan
                Start-Sleep 3; continue
            }
            Tell "To change the room: in the headset open Settings > Physical space > Space setup and update this room. Then press Start in the AETHER AR window -- the game reads it anew."
            exit 0
        }
        if (Test-Path $flag) {
            # (the game may say why: ar-restart.flag holds one line -- e.g. its music did not load, 1.0.17; empty = the headset session)
            $why = ''; try { $why = ([IO.File]::ReadAllText($flag)).Trim() } catch { }
            if (-not $why) { $why = 'The headset session was lost -- starting the game again.' }
            Status "$why ($run)"; Start-Sleep 3; continue
        }
        if ($code -eq 45) {
            # [aronce] the game found an earlier copy still holding it, and waited 20 s in vain: one stuck in its exit (it
            # left with the headset session open) or a second game (the Link library's tile). Not "the game has ended".
            Tell 'An earlier copy of the game is still running or stuck while closing, so this one could not start. Restart the Meta Horizon Link app on this PC (or restart Windows), then press Start again.' 'Warning'
            exit 0
        }
        if ($code -eq 0) { Status 'The game has ended. Press Start to play again.'; exit 0 }
        Tell "The game stopped unexpectedly (code $code). Press Start to play again. If it happens again, press Report a problem in the AETHER AR window and email the ZIP it saves on your desktop to contact@aether-xr.com." 'Warning'
        exit 0
    }
    Tell 'The headset session was lost again and again -- the game stopped. Restart Link in the headset and the Meta Horizon Link app on this PC (formerly Meta Quest Link) -- or the headset itself --, then press Start.' 'Warning'
} finally {
    if ($haveAdb) { $null = Adb @('shell', 'setprop debug.oculus.guardian_pause 0') }
    $mutex.ReleaseMutex()
}
