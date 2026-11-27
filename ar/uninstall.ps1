# AETHER AR -- removes AETHER AR from this PC. Settings > Apps > AETHER AR > Uninstall runs it (no console: plain
# Windows boxes). ar\install.ps1 registers it there (ar\shortcuts.ps1 Register-AetherApp).
#   1. copies itself to the temp folder and runs from there (the folder it is in gets deleted),
#   2. asks: remove <folder> (x GB)? -- and keep the memory card? (a copy to Documents\AETHER AR saves\<date>),
#   3. stops this folder's AETHER AR window, start script and game (the Quest boundary goes back on), and this folder's
#      own adb -- never an adb from anywhere else (Android Studio, Unity, SideQuest use theirs),
#   4. removes the "AETHER AR" shortcuts that point here, the Settings > Apps entry (and puts the Link setting of the
#      passthrough edge fix back to what was there before AETHER AR), Setup's work folder, then the folder (rd on the
#      \\?\ path: git's read-only packs and paths over 260 characters go too),
#   5. names the tools the install added (Git, Python, the build tools): they stay, other programs may use them.
# Your disc image is never touched.
#
# Tests only: -TestDir <scratch folder> with -Root <a fake install inside it> keeps everything in that folder -- the
# shortcuts it looks at, the saves, Setup's work folder -- uses the registry name -RegName (never the real one), answers
# the boxes from $env:AETHER_UNINSTALL_ANSWERS ("Yes,No,...") and writes them to <TestDir>\boxes.txt, never runs adb.
# -TestAdbName <name> (with -TestDir only): the stand-in for this folder's adb has another process name (fakeadb), so no
# real AETHER AR window on the PC ever takes the stand-in for a running adb server.
param([string]$Root, [switch]$FromTemp, [string]$TestDir, [string]$RegName = 'AETHER-AR', [string]$TestAdbName)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()
$title = 'Remove AETHER AR'
if ($TestDir) { $TestDir = [IO.Path]::GetFullPath($TestDir).TrimEnd('\'); if ($RegName -eq 'AETHER-AR') { $RegName = 'AETHER-AR-TEST' } }
$adbName = $(if ($TestDir -and $TestAdbName) { $TestAdbName } else { 'adb' })
$tmpDir = $(if ($TestDir) { $TestDir } else { [IO.Path]::GetTempPath().TrimEnd('\') })
$ulog = Join-Path $tmpDir 'AETHER-AR-uninstall.log'
function Log([string]$m) { try { Add-Content -LiteralPath $ulog -Value ('{0:yyyy-MM-dd HH:mm:ss} {1}' -f (Get-Date), $m) -Encoding UTF8 } catch { } }
function Same-Path([string]$a, [string]$b) {
    if (-not $a -or -not $b) { return $false }
    try { $a = [IO.Path]::GetFullPath($a).TrimEnd('\'); $b = [IO.Path]::GetFullPath($b).TrimEnd('\') } catch { }
    return [string]::Equals($a, $b, [StringComparison]::OrdinalIgnoreCase)
}
function Under([string]$path, [string]$dir) { return $path -and $path.StartsWith($dir.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase) }

$script:answers = @(); if ($TestDir) { $script:answers = @("$env:AETHER_UNINSTALL_ANSWERS" -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ }) }
$script:owner = $null
function Box([string]$m, [string]$buttons = 'OK', [string]$icon = 'Information', [string]$default = 'Button1') {
    Log "box [$buttons]: $($m -replace "`r?`n", ' / ')"
    if ($TestDir) {
        $a = 'OK'
        if ($buttons -ne 'OK') { $a = 'No'; if ($script:answers.Count) { $a = $script:answers[0]; $script:answers = @($script:answers | Select-Object -Skip 1) } }
        try { Add-Content -LiteralPath (Join-Path $TestDir 'boxes.txt') -Value "[$buttons -> $a]`r`n$m`r`n" -Encoding UTF8 } catch { }
        return $a
    }
    if (-not $script:owner) { $script:owner = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true; ShowInTaskbar = $false } }   # (in front of Settings)
    return [string][System.Windows.Forms.MessageBox]::Show($script:owner, $m, $title, $buttons, $icon, $default)
}

try {
# ---- 1. run from the temp folder: nothing of this process stays open in the folder it deletes
if (-not $FromTemp) {
    $Root = Split-Path -Parent $PSScriptRoot
    $copy = Join-Path $tmpDir ('AETHER-AR-uninstall-{0}.ps1' -f [guid]::NewGuid().ToString('N').Substring(0, 8))
    Copy-Item -LiteralPath $PSCommandPath -Destination $copy -Force
    $a = "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$copy`" -FromTemp -Root `"$Root`""
    if ($TestDir) { $a += " -TestDir `"$TestDir`" -RegName `"$RegName`""; if ($TestAdbName) { $a += " -TestAdbName `"$TestAdbName`"" } }
    # (minimized outside, hidden inside: Windows 11 then hands the console to no Windows Terminal window -- review 01.11.)
    $p = Start-Process powershell.exe -WindowStyle Minimized -WorkingDirectory $tmpDir -ArgumentList $a -PassThru
    if ($TestDir) { $p.WaitForExit() }
    exit 0
}
Set-Location -LiteralPath $tmpDir; [Environment]::CurrentDirectory = $tmpDir
Log "---- uninstall $Root (test: $([bool]$TestDir), entry: $RegName)"

# ---- the folder: only one that is plainly an AETHER AR install (an rd /s /q on anything else would be a disaster)
$bad = ''
try { $Root = [IO.Path]::GetFullPath($Root).TrimEnd('\') } catch { $bad = 'not a folder path' }
$ar = Join-Path $Root 'ar'
if (-not $bad -and $Root -notmatch '^[A-Za-z]:\\[^\\]+') { $bad = 'not a folder on a drive' }
if (-not $bad -and -not ((Test-Path -LiteralPath (Join-Path $ar 'VERSION')) -and (Test-Path -LiteralPath (Join-Path $ar 'AetherAR.ps1')))) { $bad = 'no ar\VERSION / ar\AetherAR.ps1 in it' }
foreach ($sys in $env:SystemRoot, $env:ProgramFiles, ${env:ProgramFiles(x86)}, $env:USERPROFILE, [Environment]::GetFolderPath('MyDocuments'), [Environment]::GetFolderPath('Desktop')) {
    if (-not $bad -and (Same-Path $Root $sys)) { $bad = 'a system or user folder' }
}
if (-not $bad -and $TestDir -and -not (Under $Root $TestDir)) { $bad = 'a test run outside its test folder' }
if ($bad) { Log "refused: $bad"; [void](Box "This is not an AETHER AR folder ($bad):`n$Root`n`nNothing was removed." 'OK' 'Error'); exit 1 }

$version = ''; try { $version = (Get-Content -LiteralPath (Join-Path $ar 'VERSION') -TotalCount 1).Trim() } catch { }
$iso = ''; try { $iso = [string](Get-Content -LiteralPath (Join-Path $ar 'config.json') -Raw | ConvertFrom-Json).iso } catch { }
# (the shell's count is quick; with a path over 260 characters inside it is empty, not an error: then file by file)
$n = $null; try { $n = (New-Object -ComObject Scripting.FileSystemObject).GetFolder($Root).Size } catch { }
$bytes = $(if ($null -ne $n -and "$n" -ne '') { [double]$n } else { [double](Get-ChildItem -LiteralPath $Root -Recurse -Force -File -ErrorAction SilentlyContinue | Measure-Object -Property Length -Sum).Sum })
$size = $(if ($bytes -ge 1GB) { '{0:N1} GB' -f ($bytes / 1GB) } else { '{0:N0} MB' -f [Math]::Max(1, $bytes / 1MB) })
$icon = $null; try { $icon = New-Object System.Drawing.Icon((Join-Path $ar 'aether-ar.ico')) } catch { }   # (read into memory now: the file goes)
function Mutex-Open([string]$n) { $m = $null; if ([System.Threading.Mutex]::TryOpenExisting($n, [ref]$m)) { $m.Dispose(); return $true }; return $false }

# an install or update running right now (Setup or the window's Install): not under its feet
if (Mutex-Open 'Local\AetherAR-install') {
    [void](Box 'An AETHER AR install or update is running right now. Let it finish (or press Cancel in the Setup window), then remove AETHER AR.' 'OK' 'Warning'); exit 1
}

# ---- 2. ask
$q = "Remove AETHER AR $version from this PC?`n`nThis deletes the folder $Root ($size): the game built from your disc, its tools and its settings.`n`nYour disc image is not touched$(if ($iso) { ":`n$iso" } else { '.' })"
if ((Box $q 'YesNo' 'Question' 'Button2') -ne 'Yes') { Log 'not removed (No)'; exit 0 }
$saves = Join-Path $Root 'games\bt3\savedata'
$hasSaves = (Test-Path -LiteralPath $saves -PathType Container) -and [bool](Get-ChildItem -LiteralPath $saves -Recurse -Force -File -ErrorAction SilentlyContinue | Select-Object -First 1)
$docs = $(if ($TestDir) { Join-Path $TestDir 'Documents' } else { [Environment]::GetFolderPath('MyDocuments') })
$dest = Join-Path $docs ('AETHER AR saves\' + (Get-Date -Format 'yyyy-MM-dd'))
if (Test-Path -LiteralPath $dest) { $dest += (Get-Date -Format '-HHmmss') }
$keep = $false
if ($hasSaves) {
    $a = Box "Keep your memory card (your saves)?`n`nYes: a copy goes to`n$dest`n`nNo: it is deleted with the folder.`nCancel: remove nothing." 'YesNoCancel' 'Question' 'Button1'
    if ($a -ne 'Yes' -and $a -ne 'No') { Log 'not removed (Cancel)'; exit 0 }
    $keep = $a -eq 'Yes'
}

# a small window while it works (deleting ~55,000 files takes a minute)
$pf = New-Object System.Windows.Forms.Form
$pf.Text = 'AETHER AR'; $pf.ClientSize = New-Object System.Drawing.Size(440, 90); $pf.FormBorderStyle = 'FixedDialog'; $pf.ControlBox = $false
$pf.StartPosition = 'CenterScreen'; $pf.TopMost = $true; $pf.BackColor = [System.Drawing.Color]::FromArgb(24, 26, 32); $pf.ForeColor = [System.Drawing.Color]::White
if ($icon) { $pf.Icon = $icon }
$pl = New-Object System.Windows.Forms.Label; $pl.Location = New-Object System.Drawing.Point(20, 20); $pl.Size = New-Object System.Drawing.Size(400, 50)
$pl.Font = New-Object System.Drawing.Font('Segoe UI', 11); $pf.Controls.Add($pl)
if ($TestDir) {   # (test windows on the second screen when there is one)
    $scr2 = [System.Windows.Forms.Screen]::AllScreens | Where-Object { -not $_.Primary } | Select-Object -First 1
    if ($scr2) { $pf.StartPosition = 'Manual'; $pf.Location = $scr2.WorkingArea.Location }
}
$pf.Show(); $script:owner = $pf
function Status([string]$m) { Log $m; $pl.Text = $m; $pf.Refresh(); [System.Windows.Forms.Application]::DoEvents() }

# ---- 3. stop what runs from this folder
Status 'Closing AETHER AR ...'
$arQ = $ar.Replace("'", "''")   # (the shortcut's -Command names the path in single quotes)
function Runs-Script($p, [string]$name) {
    $cl = "$($p.CommandLine)"; if (-not $cl -or $p.ProcessId -eq $PID -or $p.Name -notmatch '^(powershell|pwsh)\.exe$') { return $false }
    foreach ($s in "$ar\$name", "$arQ\$name") { if ($cl.IndexOf($s, [StringComparison]::OrdinalIgnoreCase) -ge 0) { return $true } }
    return $false
}
$all = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue)
$stopped = 0
# the window first (its status tick would start adb again), then the start script that waits for the headset
foreach ($name in 'AetherAR.ps1', 'start-ar.ps1') {
    foreach ($p in @($all | Where-Object { Runs-Script $_ $name })) { Log "stopping $name (pid $($p.ProcessId))"; try { Stop-Process -Id $p.ProcessId -Force } catch { }; $stopped++ }
}
# the game: asked to close (it writes its save), then ended
$game = @(Get-Process ps2EntryRunner -ErrorAction SilentlyContinue | Where-Object { Under $_.Path $Root })
foreach ($p in $game) { Log "closing the game (pid $($p.Id))"; try { [void]$p.CloseMainWindow() } catch { } }
for ($i = 0; $i -lt 8 -and @($game | Where-Object { Get-Process -Id $_.Id -ErrorAction SilentlyContinue }).Count; $i++) { Start-Sleep -Milliseconds 500 }
foreach ($p in $game) { try { Stop-Process -Id $p.Id -Force -ErrorAction Stop } catch { } }
$stopped += $game.Count
# anything else running from the folder (a build's tools), except adb (below)
foreach ($p in @($all | Where-Object { $_.ProcessId -ne $PID -and $_.Name -ne "$adbName.exe" -and (Under "$($_.ExecutablePath)" $Root) -and $_.Name -ne 'ps2EntryRunner.exe' })) {
    Log "stopping $($p.Name) (pid $($p.ProcessId))"; try { Stop-Process -Id $p.ProcessId -Force } catch { }
}
# the Quest boundary back on, as the window's Stop does (the start script stopped above never runs its own reset): with
# the adb that already runs, whichever it is -- a client of the same version never restarts it
if ($stopped -and -not $TestDir) {
    $srv = Get-Process adb -ErrorAction SilentlyContinue | Where-Object { $_.Path } | Select-Object -First 1
    if ($srv) {
        $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
        try {
            $devs = @((& $srv.Path devices 2>$null) | Where-Object { $_ -match "`tdevice$" } | ForEach-Object { ($_ -split "`t")[0] })
            foreach ($s in $devs) { & $srv.Path -s $s shell setprop debug.oculus.guardian_pause 0 2>$null | Out-Null }
            Log "boundary back on ($($devs.Count) headset(s))"
        } catch { }
        $ErrorActionPreference = $eap
    }
}
# this folder's own adb (the window's status tick started it): its server ended, then the process if it is still there.
# Only an adb.exe inside this folder -- any other one belongs to another program.
foreach ($p in @(Get-Process $adbName -ErrorAction SilentlyContinue | Where-Object { Under $_.Path $Root })) {
    Log "stopping this folder's adb ($($p.Path))"
    if (-not $TestDir) {   # (a test never runs adb: its "adb" is a stand-in, only stopped)
        $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
        try { & $p.Path kill-server 2>$null | Out-Null } catch { }
        $ErrorActionPreference = $eap
    }
    for ($i = 0; $i -lt 6 -and (Get-Process -Id $p.Id -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Milliseconds 500 }
    try { Stop-Process -Id $p.Id -Force -ErrorAction Stop } catch { }
}

# ---- the memory card, before anything is deleted (if it cannot be copied, nothing is removed)
if ($keep) {
    Status 'Copying your memory card ...'
    try {
        New-Item -ItemType Directory -Force -Path $dest | Out-Null
        Get-ChildItem -LiteralPath $saves -Force | Copy-Item -Destination $dest -Recurse -Force
        $n1 = @(Get-ChildItem -LiteralPath $saves -Recurse -Force -File).Count; $n2 = @(Get-ChildItem -LiteralPath $dest -Recurse -Force -File).Count
        if ($n2 -lt $n1) { throw "only $n2 of $n1 files arrived" }
        Log "memory card: $n1 file(s) -> $dest"
    } catch {
        $pf.Close()
        [void](Box "Your memory card could not be copied to`n$dest`n($($_.Exception.Message)).`n`nNothing was removed. Copy the folder games\bt3\savedata in $Root yourself, then remove AETHER AR again." 'OK' 'Error')
        exit 1
    }
}

# ---- 4. shortcuts, entry, Setup's work folder, the folder
Status 'Removing AETHER AR ...'
$deskDir = $(if ($TestDir) { Join-Path $TestDir 'Desktop' } else { [Environment]::GetFolderPath('Desktop') })
$progDir = $(if ($TestDir) { Join-Path $TestDir 'Programs' } else { [Environment]::GetFolderPath('Programs') })
$sh = New-Object -ComObject WScript.Shell
foreach ($lnk in (Join-Path $deskDir 'AETHER AR.lnk'), (Join-Path $progDir 'AETHER AR.lnk')) {
    if (-not (Test-Path -LiteralPath $lnk -PathType Leaf)) { continue }
    $args0 = ''; try { $args0 = "$($sh.CreateShortcut($lnk).Arguments)" } catch { }
    $m = [regex]::Match($args0, "(?i)[A-Za-z]:\\.*?\\AetherAR\.ps1")
    # (only one that starts THIS folder's window: another install's shortcut stays)
    if ($m.Success -and (Same-Path (Split-Path -Parent $m.Value.Replace("''", "'")) $ar)) { Log "removing $lnk"; Remove-Item -LiteralPath $lnk -Force -ErrorAction SilentlyContinue }
    else { Log "kept $lnk (points elsewhere)" }
}
$uk = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\$RegName"
if (Test-Path -LiteralPath $uk) {
    $loc = ''; try { $loc = [string](Get-ItemProperty -LiteralPath $uk -ErrorAction Stop).InstallLocation } catch { }
    if (-not $loc -or (Same-Path $loc $Root)) { Log "removing $uk"; Remove-Item -LiteralPath $uk -Recurse -Force -ErrorAction SilentlyContinue }
}
$tools = @()
# The Link passthrough edge fix (ar\shortcuts.ps1 Enable-AetherLinkEdgeFix): the user setting
# REMOTEHEADSET_ALPHAPREPROCCESINGSCHEME back to what was there before AETHER AR set it, as noted in this key -- removed
# when there was none, the old value when there was one. Only while it still holds AETHER AR's '0': a '0' of the
# player's own from before stays for good, and so does a value they set since. Written out here like
# Disable-AetherLinkEdgeFix (the uninstaller needs nothing from the folder it deletes). A test (-TestDir) uses the
# stand-in key HKCU:\Software\<RegName>-Environment, never the real environment. Returns 'removed', 'restored' or ''.
function Undo-LinkEdgeFix($sp) {
    if (-not $sp -or "$($sp.LinkAlphaNoted)" -ne '1') { return '' }
    $name = 'REMOTEHEADSET_ALPHAPREPROCCESINGSCHEME'
    $ek = $(if ($RegName -ne 'AETHER-AR') { "HKCU:\Software\$RegName-Environment" } else { '' })
    $cur = $(if ($ek) { try { [string](Get-ItemProperty -LiteralPath $ek -Name $name -ErrorAction Stop).$name } catch { $null } } else { [Environment]::GetEnvironmentVariable($name, 'User') })
    if ("$cur" -ne '0') { Log "Link edge setting: '$cur' is not AETHER AR's -- left as it is"; return '' }
    $old = $(if ("$($sp.LinkAlphaHad)" -eq '1') { "$($sp.LinkAlphaPrev)" } else { '' })
    if ($old -eq '0') { Log "Link edge setting: the player's own '0' from before -- left as it is"; return '' }
    if ($ek) {
        if ($old) { New-ItemProperty -LiteralPath $ek -Name $name -PropertyType String -Value $old -Force | Out-Null } else { Remove-ItemProperty -LiteralPath $ek -Name $name -ErrorAction SilentlyContinue }
    } else { [Environment]::SetEnvironmentVariable($name, $(if ($old) { $old } else { $null }), 'User') }
    Log $(if ($old) { "Link edge setting: back to '$old'" } else { 'Link edge setting: removed (AETHER AR had added it)' })
    return $(if ($old) { 'restored' } else { 'removed' })
}
# Smooth Link over the cable (1.0.16, ar\shortcuts.ps1 Enable-AetherLinkRateFix): REMOTEHEADSET_BITRATEMBPS, the same
# way as the edge fix above, from its own note (LinkRateNoted / LinkRateHad / LinkRatePrev); only while it still holds
# AETHER AR's 100.
function Undo-LinkRateFix($sp) {
    if (-not $sp -or "$($sp.LinkRateNoted)" -ne '1') { return '' }
    $name = 'REMOTEHEADSET_BITRATEMBPS'
    $ek = $(if ($RegName -ne 'AETHER-AR') { "HKCU:\Software\$RegName-Environment" } else { '' })
    $cur = $(if ($ek) { try { [string](Get-ItemProperty -LiteralPath $ek -Name $name -ErrorAction Stop).$name } catch { $null } } else { [Environment]::GetEnvironmentVariable($name, 'User') })
    if ("$cur" -ne '100') { Log "Link bitrate setting: '$cur' is not AETHER AR's -- left as it is"; return '' }
    $old = $(if ("$($sp.LinkRateHad)" -eq '1') { "$($sp.LinkRatePrev)" } else { '' })
    if ($old -eq '100') { Log "Link bitrate setting: the player's own '100' from before -- left as it is"; return '' }
    if ($ek) {
        if ($old) { New-ItemProperty -LiteralPath $ek -Name $name -PropertyType String -Value $old -Force | Out-Null } else { Remove-ItemProperty -LiteralPath $ek -Name $name -ErrorAction SilentlyContinue }
    } else { [Environment]::SetEnvironmentVariable($name, $(if ($old) { $old } else { $null }), 'User') }
    Log $(if ($old) { "Link bitrate setting: back to '$old'" } else { 'Link bitrate setting: removed (AETHER AR had added it)' })
    return $(if ($old) { 'restored' } else { 'removed' })
}
$edgeUndone = ''; $rateUndone = ''
$sk = "HKCU:\Software\$RegName"
if (Test-Path -LiteralPath $sk) {
    $sp = $null; try { $sp = Get-ItemProperty -LiteralPath $sk -ErrorAction Stop } catch { }
    # (another install registered since: its key, the tools it needs and the Link edge fix it uses stay)
    if (-not $sp -or -not $sp.InstallDir -or (Same-Path ([string]$sp.InstallDir) $Root)) {
        if ($sp) { $tools = @($sp.InstalledTools | Where-Object { $_ }) }
        # (before the key goes: the note is in it; a failure here is said at the end, the rest goes on)
        try { $edgeUndone = Undo-LinkEdgeFix $sp } catch { $edgeUndone = "failed: $($_.Exception.Message)"; Log "Link edge setting: $edgeUndone" }
        try { $rateUndone = Undo-LinkRateFix $sp } catch { $rateUndone = "failed: $($_.Exception.Message)"; Log "Link bitrate setting: $rateUndone" }
        Log "removing $sk"; Remove-Item -LiteralPath $sk -Recurse -Force -ErrorAction SilentlyContinue
    }
}
$work = $(if ($TestDir) { Join-Path $TestDir 'AETHER-AR-setup' } else { Join-Path $env:LOCALAPPDATA 'AETHER-AR-setup' })
if ((Test-Path -LiteralPath $work) -and -not (Mutex-Open 'Local\AetherAR-setup-window')) { Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue }
# the folder: rd on the \\?\ path (Remove-Item fails on git's read-only packs and on paths over 260 characters);
# tried three times -- a process that was just stopped can hold a file for a moment
for ($i = 0; $i -lt 3 -and (Test-Path -LiteralPath $Root); $i++) {
    if ($i) { Start-Sleep -Seconds 2 }
    $rd = Start-Process cmd.exe -ArgumentList "/d /c rd /s /q `"\\?\$Root`"" -WorkingDirectory $tmpDir -NoNewWindow -Wait -PassThru
    Log "rd /s /q: exit $($rd.ExitCode)"
}
$left = Test-Path -LiteralPath $Root
Log $(if ($left) { "NOT all removed: $Root" } else { "removed: $Root" })
$pf.Close(); $script:owner = $null

# ---- 5. what is left, said once
$names = @{ 'Git.Git' = 'Git'; 'Python.Python.3.12' = 'Python 3.12'; 'Kitware.CMake' = 'CMake'; 'Ninja-build.Ninja' = 'Ninja'
            'Microsoft.VisualStudio.2022.BuildTools' = 'Visual Studio Build Tools 2022 (about 8 GB)'
            'Microsoft.VisualStudio.Component.VC.Llvm.Clang' = 'the C++ / Clang parts added to your Visual Studio (Visual Studio Installer > Modify)' }
$out = @()
if ($left) { $out += "AETHER AR is removed, but some files in $Root could not be deleted (still in use). Restart the PC, then delete that folder." }
else { $out += 'AETHER AR is removed from this PC.' }
if ($keep) { $out += "Your memory card is in:`n$dest`nTo use it again, copy what is in it into games\bt3\savedata of a new install." }
if ($iso -and (Test-Path -LiteralPath $iso)) { $out += "Your disc image is still at:`n$iso" }
if ($edgeUndone -eq 'removed') { $out += 'The Meta Horizon Link setting AETHER AR had added (the passthrough edge fix) is removed again. Link drops it the next time it starts.' }
elseif ($edgeUndone -eq 'restored') { $out += 'The Meta Horizon Link setting AETHER AR had changed (the passthrough edge fix) is back to what it was before. Link uses it the next time it starts.' }
elseif ($edgeUndone) { $out += "AETHER AR could not undo its Meta Horizon Link setting (the passthrough edge fix): $($edgeUndone -replace '^failed: ', ''). It does no harm to other programs." }
if ($rateUndone -eq 'removed') { $out += 'The Meta Horizon Link setting AETHER AR had added (smooth Link over the cable, 100 Mbit/s) is removed again. Link drops it the next time it starts.' }
elseif ($rateUndone -eq 'restored') { $out += 'The Meta Horizon Link setting AETHER AR had changed (smooth Link over the cable, 100 Mbit/s) is back to what it was before. Link uses it the next time it starts.' }
elseif ($rateUndone) { $out += "AETHER AR could not undo its Meta Horizon Link setting (smooth Link over the cable): $($rateUndone -replace '^failed: ', ''). It does no harm to other programs." }
if ($tools.Count) {
    $out += "When it was installed, AETHER AR also put these tools on this PC:`n" + (($tools | ForEach-Object { '  - ' + $(if ($names[$_]) { $names[$_] } else { $_ }) }) -join "`n") +
            "`nThey stay, because other programs may use them. If you do not need them, remove them in Settings > Apps."
}
[void](Box ($out -join "`n`n") 'OK' $(if ($left) { 'Warning' } else { 'Information' }))
Log 'END'
} catch {
    Log "ERROR: $($_.Exception.Message) $($_.ScriptStackTrace)"
    try { if ($pf) { $pf.Close() } } catch { }
    $script:owner = $null
    [void](Box "Removing AETHER AR stopped:`n`n$($_.Exception.Message)`n`n(Details: $ulog)" 'OK' 'Error')
    Log 'END (error)'
} finally {
    if ($FromTemp) { Remove-Item -LiteralPath $PSCommandPath -Force -ErrorAction SilentlyContinue }   # (this temp copy)
}
