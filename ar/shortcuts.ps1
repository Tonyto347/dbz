# AETHER AR -- its place in Windows: the "AETHER AR" shortcuts (desktop + Start menu), the entry in Settings > Apps,
# and the Link passthrough edge fix (a user environment variable, see the end of this file). Dot-sourced, it only
# defines functions:
#   ar\install.ps1    Set-AetherShortcuts $ar; Register-AetherApp $ar      (at install; not under -NoShortcuts)
#                     Enable-AetherLinkEdgeFix                             (at install, unless it is off in Options)
#   ar\AetherAR.ps1   Set-AetherShortcuts $ar -Repair                      (at every start of the window)
#                     Enable-/Disable-AetherLinkEdgeFix, Get-AetherLinkEdge, Restart-AetherLinkServer (its line, Start)
#   (ar\uninstall.ps1 undoes the edge fix with its own copy of Disable-AetherLinkEdgeFix: it needs nothing from the
#   folder it deletes)
# All per user (HKCU, the user's own Start menu): no admin rights.
# The -Desktop/-Programs/-RegName parameters exist for tests only: a test points them at a scratch folder and a test
# key name, so the player's own shortcuts and entry are never touched. A test key name also moves the edge fix's
# variable to a stand-in key (Get-AetherEnvKey): a test never changes the user's real environment.

$script:AetherDescription = 'AETHER AR -- Budokai Tenkaichi 3 in your room (Meta Quest)'

# A path inside the single quotes of a -Command: every ' doubled
function Aether-Quote([string]$s) { return "'" + $s.Replace("'", "''") + "'" }

# What the shortcut runs: powershell.exe always exists, so a shortcut to a moved or deleted folder used to do nothing at
# all on a click. The guard says so in a box instead. (Minimized outside via the shortcut's WindowStyle 7, hidden
# inside: Windows 11 then hands the console to no Windows Terminal window -- review 01.11.)
function Get-AetherLaunchArgs([string]$ArDir) {
    $root = Split-Path -Parent $ArDir
    $msg = "AETHER AR is no longer in $root (moved or removed). Start it with AETHER AR.cmd in its new folder, or install it again with Install AETHER AR.cmd from the AETHER AR package."
    $a = "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -Command `"`$p=$(Aether-Quote (Join-Path $ArDir 'AetherAR.ps1')); " +
         "if (Test-Path -LiteralPath `$p) { & `$p } else { Add-Type -AssemblyName System.Windows.Forms; " +
         "[void][System.Windows.Forms.MessageBox]::Show($(Aether-Quote $msg),'AETHER AR') }`""
    # (a shortcut's arguments end at 1024 characters; the install folder is at most 40, so this is far below -- the
    # plain start is the safe side if it ever were not)
    if ($a.Length -gt 1000) { $a = "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$(Join-Path $ArDir 'AetherAR.ps1')`"" }
    return $a
}

# The AetherAR.ps1 a shortcut starts ('' when it is no AETHER AR shortcut). Old shortcuts (-File "...") count too.
function Get-AetherLinkTarget([string]$lnk) {
    if (-not (Test-Path -LiteralPath $lnk -PathType Leaf)) { return '' }
    try { $a = (New-Object -ComObject WScript.Shell).CreateShortcut($lnk).Arguments } catch { return '' }
    $m = [regex]::Match("$a", "(?i)[A-Za-z]:\\.*?\\AetherAR\.ps1")
    if (-not $m.Success) { return '' }
    return $m.Value.Replace("''", "'")
}
function Test-AetherSamePath([string]$a, [string]$b) {
    if (-not $a -or -not $b) { return $false }
    try { $a = [IO.Path]::GetFullPath($a).TrimEnd('\'); $b = [IO.Path]::GetFullPath($b).TrimEnd('\') } catch { }
    return [string]::Equals($a, $b, [StringComparison]::OrdinalIgnoreCase)
}

function Write-AetherLink([string]$lnk, [string]$ArDir) {
    $dir = Split-Path -Parent $lnk
    if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    $l = (New-Object -ComObject WScript.Shell).CreateShortcut($lnk)
    $l.TargetPath = 'powershell.exe'
    $l.Arguments = Get-AetherLaunchArgs $ArDir
    $l.WorkingDirectory = $ArDir
    $ico = Join-Path $ArDir 'aether-ar.ico'
    $l.IconLocation = $(if (Test-Path -LiteralPath $ico) { "$ico,0" } else { "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe,0" })
    $l.Description = $script:AetherDescription
    $l.WindowStyle = 7   # (minimized: see Get-AetherLaunchArgs)
    $l.Save()
}

# The folder Windows knows as the AETHER AR install (HKCU:\Software\AETHER-AR InstallDir), or ''
function Get-AetherInstallDir([string]$RegName = 'AETHER-AR') {
    try { return [string](Get-ItemProperty -LiteralPath "HKCU:\Software\$RegName" -Name InstallDir -ErrorAction Stop).InstallDir } catch { return '' }
}

# Without -Repair (install time): both shortcuts written for this folder.
# With -Repair (the window, at every start): the Start-menu entry is put back when it is missing, or re-pointed when it
# points to a folder that is gone (moved); the desktop one only re-pointed when it exists and points to a gone folder --
# a desktop shortcut the player deleted stays deleted. Only for the install Windows knows (InstallDir), or when none is
# known or that one is gone: a second, test install (installed with -NoShortcuts) never takes the player's entries.
# A moved install also takes its Settings > Apps entry along. Never throws; returns what it wrote.
function Set-AetherShortcuts([string]$ArDir, [switch]$Repair, [string]$Desktop, [string]$Programs, [string]$RegName = 'AETHER-AR') {
    $done = @()
    try {
        $ArDir = [IO.Path]::GetFullPath($ArDir).TrimEnd('\')
        if (-not $Desktop) { $Desktop = [Environment]::GetFolderPath('Desktop') }
        if (-not $Programs) { $Programs = [Environment]::GetFolderPath('Programs') }
        $deskLnk = Join-Path $Desktop 'AETHER AR.lnk'; $startLnk = Join-Path $Programs 'AETHER AR.lnk'
        $me = Join-Path $ArDir 'AetherAR.ps1'
        if (-not $Repair) {
            foreach ($lnk in $startLnk, $deskLnk) { try { Write-AetherLink $lnk $ArDir; $done += $lnk } catch { } }
            return $done
        }
        $known = Get-AetherInstallDir $RegName
        $knownAlive = $known -and (Test-Path -LiteralPath (Join-Path $known 'ar\AetherAR.ps1'))
        if ($knownAlive -and -not (Test-AetherSamePath $known (Split-Path -Parent $ArDir))) { return $done }   # (another install owns them)
        $t = Get-AetherLinkTarget $startLnk
        if (-not $t -or (-not (Test-AetherSamePath $t $me) -and -not (Test-Path -LiteralPath $t))) {
            try { Write-AetherLink $startLnk $ArDir; $done += $startLnk } catch { }
        }
        $t = Get-AetherLinkTarget $deskLnk
        if ($t -and -not (Test-AetherSamePath $t $me) -and -not (Test-Path -LiteralPath $t)) {
            try { Write-AetherLink $deskLnk $ArDir; $done += $deskLnk } catch { }
        }
        # the folder was moved: Settings > Apps follows it (its Uninstall would otherwise say "no longer there")
        if ($known -and -not $knownAlive) { try { Register-AetherApp $ArDir -RegName $RegName; $done += "HKCU:\Software\$RegName" } catch { } }
    } catch { }
    return $done
}

# Size of a folder in bytes (the shell's own count first: it takes a second for the ~55,000 files of an install)
function Get-AetherFolderBytes([string]$dir) {
    # (with a path over 260 characters inside, its Size is empty rather than an error: then counted file by file)
    $n = $null; try { $n = (New-Object -ComObject Scripting.FileSystemObject).GetFolder($dir).Size } catch { }
    if ($null -ne $n -and "$n" -ne '') { return [double]$n }
    $s = (Get-ChildItem -LiteralPath $dir -Recurse -Force -File -ErrorAction SilentlyContinue | Measure-Object -Property Length -Sum).Sum
    return [double]$s
}

# The entry in Settings > Apps (HKCU: no admin) and the install folder for the next Setup (S11: it finds the install
# and its disc). Uninstall runs ar\uninstall.ps1 -- guarded like the shortcut: when the folder is gone already, the
# entry removes itself and says so (else it would stay in the list for good).
function Register-AetherApp([string]$ArDir, [string]$RegName = 'AETHER-AR') {
    $ArDir = [IO.Path]::GetFullPath($ArDir).TrimEnd('\')
    $root = Split-Path -Parent $ArDir
    $version = ''; try { $version = (Get-Content -LiteralPath (Join-Path $ArDir 'VERSION') -TotalCount 1 -ErrorAction Stop).Trim() } catch { }
    $key = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\$RegName"
    $un = Join-Path $ArDir 'uninstall.ps1'
    $gone = "AETHER AR is no longer in $root (it was removed or moved), so there is nothing to uninstall there. Its entry is now removed from this list."
    $cmd = "powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -Command `"`$p=$(Aether-Quote $un); " +
           "if (Test-Path -LiteralPath `$p) { & `$p } else { Remove-Item -LiteralPath $(Aether-Quote $key) -Recurse -ErrorAction SilentlyContinue; " +
           "Add-Type -AssemblyName System.Windows.Forms; [void][System.Windows.Forms.MessageBox]::Show($(Aether-Quote $gone),'AETHER AR') }`""
    $kb = [int][Math]::Min([int]::MaxValue, [Math]::Ceiling((Get-AetherFolderBytes $root) / 1KB))
    if (-not (Test-Path -LiteralPath $key)) { New-Item -Path $key -Force | Out-Null }
    $str = [ordered]@{ DisplayName = 'AETHER AR'; DisplayVersion = $version; Publisher = 'AETHER (unofficial fan mod)'
                       DisplayIcon = (Join-Path $ArDir 'aether-ar.ico'); InstallLocation = $root; UninstallString = $cmd
                       InstallDate = (Get-Date -Format 'yyyyMMdd') }
    foreach ($n in $str.Keys) { New-ItemProperty -LiteralPath $key -Name $n -PropertyType String -Value $str[$n] -Force | Out-Null }
    foreach ($n in 'NoModify', 'NoRepair') { New-ItemProperty -LiteralPath $key -Name $n -PropertyType DWord -Value 1 -Force | Out-Null }
    New-ItemProperty -LiteralPath $key -Name EstimatedSize -PropertyType DWord -Value $kb -Force | Out-Null
    $sw = "HKCU:\Software\$RegName"
    if (-not (Test-Path -LiteralPath $sw)) { New-Item -Path $sw -Force | Out-Null }
    New-ItemProperty -LiteralPath $sw -Name InstallDir -PropertyType String -Value $root -Force | Out-Null
}

# A tool the install put on this PC (its winget id): the uninstaller names it at the end ("it stays, other programs may
# use it"). It is kept outside the install folder, which the uninstaller deletes. Never throws.
function Add-AetherInstalledTool([string]$Id, [string]$RegName = 'AETHER-AR') {
    if (-not $Id) { return }
    try {
        $sw = "HKCU:\Software\$RegName"
        if (-not (Test-Path -LiteralPath $sw)) { New-Item -Path $sw -Force | Out-Null }
        $have = @(); try { $have = @((Get-ItemProperty -LiteralPath $sw -Name InstalledTools -ErrorAction Stop).InstalledTools | Where-Object { $_ }) } catch { }
        if ($have -notcontains $Id) { New-ItemProperty -LiteralPath $sw -Name InstalledTools -PropertyType MultiString -Value ([string[]]($have + $Id)) -Force | Out-Null }
    } catch { }
}

# ---- The Link passthrough edge fix (1.0.14)
# Testers saw a black, slightly offset "shadow" behind the fighters and behind the aiming ray; the developer's PC showed
# none. It is Meta Horizon Link's: it sends the picture's transparency (alpha) with its default scheme "downscale" and
# scales it up again in the headset about 1.5 % too tall, so every bright object gets a black band along one edge
# (measured 14.10.: 11 px on average, 0 px with the fix). Link's own setting RemoteHeadset/AlphaPreprocessingScheme = 0
# ("alphaAsIsInYplane", the alpha at full size) cures it. Link takes it from the USER environment variable below (not
# from the registry -- tried), and only when its server OVRServer_x64 starts. The developer had set it by hand and the
# mod never did: testers had the edge. Now the install and the window set it (per user: no admin), the window restarts
# Link's server once so it is read (Restart-AetherLinkServer, with a word first), and the uninstaller puts back exactly
# what was there. Only this one variable here: Link's streaming ones (REMOTEHEADSET_HEVC / DBR / DBRMAX) are never
# touched; REMOTEHEADSET_BITRATEMBPS has its own section and its own note below (smooth Link over the cable, 1.0.16).
# What was there is noted once, in HKCU:\Software\<RegName> (the key the uninstaller reads before it removes it):
#   LinkAlphaNoted   1 = noted (the first time AETHER AR turned the fix on)
#   LinkAlphaHad     1 = the variable existed then, LinkAlphaPrev = its value (a '0' of the player's own stays for good)
#   LinkAlphaSetAt   when AETHER AR last wrote it (UTC, round-trip text): an OVRServer_x64 started before has not read it
#   LinkAlphaTried   the LinkAlphaSetAt a Link restart was made for: at most one restart per change
$script:AetherLinkAlphaVar = 'REMOTEHEADSET_ALPHAPREPROCCESINGSCHEME'   # (Link's own spelling, "PREPROCCESING")
$script:AetherLinkNoteNames = @('LinkAlphaNoted', 'LinkAlphaHad', 'LinkAlphaPrev', 'LinkAlphaSetAt', 'LinkAlphaTried')

# Where the variable lives: '' = the user's real environment (HKCU\Environment, through .NET: Windows is told);
# a test RegName (not 'AETHER-AR') = the stand-in key HKCU:\Software\<RegName>-Environment
function Get-AetherEnvKey([string]$RegName) { if ($RegName -and $RegName -ne 'AETHER-AR') { return "HKCU:\Software\$RegName-Environment" }; return '' }
function Get-AetherUserEnv([string]$Name, [string]$RegName = 'AETHER-AR') {
    $k = Get-AetherEnvKey $RegName
    if (-not $k) { return [Environment]::GetEnvironmentVariable($Name, 'User') }
    try { return [string](Get-ItemProperty -LiteralPath $k -Name $Name -ErrorAction Stop).$Name } catch { return $null }
}
# ($Value $null or '' removes it -- untyped: a [string] parameter would turn $null into '')
function Set-AetherUserEnv([string]$Name, $Value, [string]$RegName = 'AETHER-AR') {
    $k = Get-AetherEnvKey $RegName
    if (-not $k) { [Environment]::SetEnvironmentVariable($Name, $(if ([string]::IsNullOrEmpty($Value)) { $null } else { [string]$Value }), 'User'); return }
    if ([string]::IsNullOrEmpty($Value)) { Remove-ItemProperty -LiteralPath $k -Name $Name -ErrorAction SilentlyContinue; return }
    if (-not (Test-Path -LiteralPath $k)) { New-Item -Path $k -Force | Out-Null }
    New-ItemProperty -LiteralPath $k -Name $Name -PropertyType String -Value ([string]$Value) -Force | Out-Null
}
function Get-AetherLinkNote([string]$RegName = 'AETHER-AR') {
    try { $n = Get-ItemProperty -LiteralPath "HKCU:\Software\$RegName" -ErrorAction Stop } catch { return $null }
    if ("$($n.LinkAlphaNoted)" -ne '1') { return $null }
    return $n
}
function Set-AetherLinkNote([string]$RegName, [string]$Name, [string]$Type, $Value) {
    $sw = "HKCU:\Software\$RegName"
    if (-not (Test-Path -LiteralPath $sw)) { New-Item -Path $sw -Force | Out-Null }
    New-ItemProperty -LiteralPath $sw -Name $Name -PropertyType $Type -Value $Value -Force | Out-Null
}

# On: the variable at '0' for this user; what was there noted first (once). $true when it wrote the variable (Link has
# to restart to read it), $false when it was '0' already (nothing changed, nothing to restart). Throws when it cannot.
function Enable-AetherLinkEdgeFix([string]$RegName = 'AETHER-AR') {
    $name = $script:AetherLinkAlphaVar
    $cur = Get-AetherUserEnv $name $RegName
    if (-not (Get-AetherLinkNote $RegName)) {   # (noted in full before the variable is touched, "Noted" last)
        $had = -not [string]::IsNullOrEmpty($cur)
        if ($had) { Set-AetherLinkNote $RegName 'LinkAlphaPrev' String "$cur" }
        else { Remove-ItemProperty -LiteralPath "HKCU:\Software\$RegName" -Name 'LinkAlphaPrev' -ErrorAction SilentlyContinue }
        Set-AetherLinkNote $RegName 'LinkAlphaHad' DWord ([int]$had)
        Set-AetherLinkNote $RegName 'LinkAlphaNoted' DWord 1
    }
    if ("$cur" -eq '0') { return $false }
    Set-AetherUserEnv $name '0' $RegName
    if ((Get-AetherUserEnv $name $RegName) -ne '0') { throw "the user setting $name could not be written" }
    Set-AetherLinkNote $RegName 'LinkAlphaSetAt' String ([datetime]::UtcNow.ToString('o'))
    return $true
}

# Off (Options), the same as the uninstaller's: the variable back to what the note says was there -- removed when there
# was none, the old value when there was one. Only while it still holds AETHER AR's '0': a '0' of the player's own from
# before stays, and so does a value set since (theirs). The note goes (turned on again, it is noted afresh). Returns
# 'removed', 'restored', 'kept' or '' (nothing was noted).
function Disable-AetherLinkEdgeFix([string]$RegName = 'AETHER-AR') {
    $n = Get-AetherLinkNote $RegName
    if (-not $n) { return '' }
    $name = $script:AetherLinkAlphaVar
    $did = 'kept'
    if ((Get-AetherUserEnv $name $RegName) -eq '0') {
        if ("$($n.LinkAlphaHad)" -ne '1') { Set-AetherUserEnv $name $null $RegName; $did = 'removed' }
        elseif ("$($n.LinkAlphaPrev)" -ne '0') { Set-AetherUserEnv $name "$($n.LinkAlphaPrev)" $RegName; $did = 'restored' }
    }
    foreach ($v in $script:AetherLinkNoteNames) { Remove-ItemProperty -LiteralPath "HKCU:\Software\$RegName" -Name $v -ErrorAction SilentlyContinue }
    return $did
}

# The state, for the window's line and its Start: On (the variable is '0'), Running (Link's server), Stale (it runs
# since before AETHER AR wrote the variable: it has not read it), RestartDue (stale, and no restart made for this change
# yet), plus the raw values for a report. A server whose start time cannot be read counts as not stale: nothing to
# compare (it reads the variable at its next start anyway).
function Get-AetherLinkEdge([string]$RegName = 'AETHER-AR', [string]$ProcessName = 'OVRServer_x64') {
    $cur = Get-AetherUserEnv $script:AetherLinkAlphaVar $RegName
    $n = Get-AetherLinkNote $RegName
    $setAt = $null
    if ($n -and $n.LinkAlphaSetAt) {
        try { $setAt = [datetime]::Parse("$($n.LinkAlphaSetAt)", [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::RoundtripKind).ToUniversalTime() } catch { }
    }
    $tried = [bool]($setAt -and "$($n.LinkAlphaTried)" -eq "$($n.LinkAlphaSetAt)")
    $srv = @(Get-Process $ProcessName -ErrorAction SilentlyContinue)
    $started = $null
    foreach ($p in $srv) { try { $t = $p.StartTime.ToUniversalTime(); if (-not $started -or $t -lt $started) { $started = $t } } catch { } }
    $stale = [bool](($cur -eq '0') -and $setAt -and $started -and $started -lt $setAt)
    return [pscustomobject]@{ Value = $cur; On = ($cur -eq '0'); Noted = [bool]$n; Running = [bool]$srv.Count; ServerStart = $started
                              SetAt = $setAt; Stale = $stale; Tried = $tried; RestartDue = ($stale -and -not $tried) }
}

# Link's server restarted, so it reads the variable: OVRServer_x64 only. It runs under the player's own account, and
# Meta's service (OVRService, SYSTEM) starts it again at once, with the user's new environment. Never the service,
# never another process. A running Link session in the headset drops (the player turns Link on again there). The try is
# noted first (LinkAlphaTried): at most one restart per change, whatever happens. Waits up to $TimeoutSec for the new
# server, then $SettleSec more for it to come up ($Pump keeps a window alive meanwhile). Returns Back (the new server
# runs), Stopped (the old one could be stopped) and Why (what went wrong, '' when it is back).
function Restart-AetherLinkServer([string]$RegName = 'AETHER-AR', [string]$ProcessName = 'OVRServer_x64', [int]$TimeoutSec = 30, [int]$SettleSec = 5, [scriptblock]$Pump) {
    $n = Get-AetherLinkNote $RegName
    if ($n -and $n.LinkAlphaSetAt) { try { Set-AetherLinkNote $RegName 'LinkAlphaTried' String "$($n.LinkAlphaSetAt)" } catch { } }
    $rn = Get-AetherLinkRateNote $RegName   # (smooth Link over the cable: the same one restart reads it)
    if ($rn -and $rn.LinkRateSetAt) { try { Set-AetherLinkNote $RegName 'LinkRateTried' String "$($rn.LinkRateSetAt)" } catch { } }
    $old = @(Get-Process $ProcessName -ErrorAction SilentlyContinue)
    if (-not $old.Count) { return [pscustomobject]@{ Back = $true; Stopped = $false; Why = '' } }   # (not running: it reads it when it starts)
    $ids = @($old | ForEach-Object { $_.Id })
    foreach ($p in $old) {
        try { Stop-Process -Id $p.Id -ErrorAction Stop }
        catch { if (Get-Process -Id $p.Id -ErrorAction SilentlyContinue) { return [pscustomobject]@{ Back = $false; Stopped = $false; Why = $_.Exception.Message } } }   # (gone by itself meanwhile: fine)
    }
    $wait = { param([int]$ms) $end = [datetime]::UtcNow.AddMilliseconds($ms); do { if ($Pump) { & $Pump }; Start-Sleep -Milliseconds 100 } while ([datetime]::UtcNow -lt $end) }
    $until = [datetime]::UtcNow.AddSeconds($TimeoutSec)
    while ([datetime]::UtcNow -lt $until) {
        & $wait 400
        if (@(Get-Process $ProcessName -ErrorAction SilentlyContinue | Where-Object { $ids -notcontains $_.Id }).Count) {
            & $wait ($SettleSec * 1000)
            return [pscustomobject]@{ Back = $true; Stopped = $true; Why = '' }
        }
    }
    return [pscustomobject]@{ Back = $false; Stopped = $true; Why = "it did not start again within $TimeoutSec seconds" }
}

# ---- Smooth Link over the cable (1.0.16)
# Started from the headset's Quick Settings, Link over USB now runs on its new transport (USB3_DISCO in the service log),
# and that one cannot use Link's dynamic bitrate ("isDynamicBitrateEnabled: Failed to get dynamic bitrate state"): it
# sends a fixed 200 Mbit/s at 4096 px. The Quest 3 needs 15-18 ms to decode such a frame -- more than one frame at 72 Hz
# (13.9 ms) -- so a queue builds: measured 10.11., Link predicted every frame further ahead, 50 ms -> 1.3-2 s, and every
# button and the HUD panel lagged. Link's own setting RemoteHeadset/BitrateMbps = 100 (the user environment variable
# below; read when OVRServer_x64 starts, like the edge fix) keeps it at 30-55 ms on both USB transports.
# RemoteHeadset/MaxBitrateMbps does NOT cap that fixed rate (tried). BitrateMbps also turns the dynamic bitrate off, so a
# player on Air Link with weak Wi-Fi turns it off in Options. Noted and put back exactly like the edge fix, in its own
# values of HKCU:\Software\<RegName>: LinkRateNoted / LinkRateHad / LinkRatePrev / LinkRateSetAt / LinkRateTried.
$script:AetherLinkRateVar = 'REMOTEHEADSET_BITRATEMBPS'
$script:AetherLinkRateValue = '100'
$script:AetherLinkRateNoteNames = @('LinkRateNoted', 'LinkRateHad', 'LinkRatePrev', 'LinkRateSetAt', 'LinkRateTried')
function Get-AetherLinkRateNote([string]$RegName = 'AETHER-AR') {
    try { $n = Get-ItemProperty -LiteralPath "HKCU:\Software\$RegName" -ErrorAction Stop } catch { return $null }
    if ("$($n.LinkRateNoted)" -ne '1') { return $null }
    return $n
}
# On: the variable at 100 for this user; what was there noted first (once). $true when it wrote it (Link has to restart),
# $false when it was 100 already. Throws when it cannot.
function Enable-AetherLinkRateFix([string]$RegName = 'AETHER-AR') {
    $name = $script:AetherLinkRateVar; $want = $script:AetherLinkRateValue
    $cur = Get-AetherUserEnv $name $RegName
    if (-not (Get-AetherLinkRateNote $RegName)) {   # (noted in full before the variable is touched, "Noted" last)
        $had = -not [string]::IsNullOrEmpty($cur)
        if ($had) { Set-AetherLinkNote $RegName 'LinkRatePrev' String "$cur" }
        else { Remove-ItemProperty -LiteralPath "HKCU:\Software\$RegName" -Name 'LinkRatePrev' -ErrorAction SilentlyContinue }
        Set-AetherLinkNote $RegName 'LinkRateHad' DWord ([int]$had)
        Set-AetherLinkNote $RegName 'LinkRateNoted' DWord 1
    }
    if ("$cur" -eq $want) { return $false }
    Set-AetherUserEnv $name $want $RegName
    if ((Get-AetherUserEnv $name $RegName) -ne $want) { throw "the user setting $name could not be written" }
    Set-AetherLinkNote $RegName 'LinkRateSetAt' String ([datetime]::UtcNow.ToString('o'))
    return $true
}
# Off (Options), the same as the uninstaller's: back to what the note says was there, only while it still holds
# AETHER AR's 100 (a 100 of the player's own from before stays, and so does a value set since). The note goes.
# Returns 'removed', 'restored', 'kept' or '' (nothing was noted).
function Disable-AetherLinkRateFix([string]$RegName = 'AETHER-AR') {
    $n = Get-AetherLinkRateNote $RegName
    if (-not $n) { return '' }
    $name = $script:AetherLinkRateVar; $want = $script:AetherLinkRateValue
    $did = 'kept'
    if ((Get-AetherUserEnv $name $RegName) -eq $want) {
        if ("$($n.LinkRateHad)" -ne '1') { Set-AetherUserEnv $name $null $RegName; $did = 'removed' }
        elseif ("$($n.LinkRatePrev)" -ne $want) { Set-AetherUserEnv $name "$($n.LinkRatePrev)" $RegName; $did = 'restored' }
    }
    foreach ($v in $script:AetherLinkRateNoteNames) { Remove-ItemProperty -LiteralPath "HKCU:\Software\$RegName" -Name $v -ErrorAction SilentlyContinue }
    return $did
}
# The state, like Get-AetherLinkEdge: On (the variable is 100), Running, Stale (Link's server runs since before AETHER AR
# wrote it), RestartDue (stale, no restart made for this change yet), and the raw values for a report.
function Get-AetherLinkRate([string]$RegName = 'AETHER-AR', [string]$ProcessName = 'OVRServer_x64') {
    $cur = Get-AetherUserEnv $script:AetherLinkRateVar $RegName
    $n = Get-AetherLinkRateNote $RegName
    $setAt = $null
    if ($n -and $n.LinkRateSetAt) {
        try { $setAt = [datetime]::Parse("$($n.LinkRateSetAt)", [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::RoundtripKind).ToUniversalTime() } catch { }
    }
    $tried = [bool]($setAt -and "$($n.LinkRateTried)" -eq "$($n.LinkRateSetAt)")
    $srv = @(Get-Process $ProcessName -ErrorAction SilentlyContinue)
    $started = $null
    foreach ($p in $srv) { try { $t = $p.StartTime.ToUniversalTime(); if (-not $started -or $t -lt $started) { $started = $t } } catch { } }
    $on = ($cur -eq $script:AetherLinkRateValue)
    $stale = [bool]($on -and $setAt -and $started -and $started -lt $setAt)
    return [pscustomobject]@{ Value = $cur; On = $on; Noted = [bool]$n; Running = [bool]$srv.Count; ServerStart = $started
                              SetAt = $setAt; Stale = $stale; Tried = $tried; RestartDue = ($stale -and -not $tried) }
}
