# AETHER AR -- draws the app icon, ar\aether-ar.ico: a dark disc with a blue ring and the AETHER ligature "Æ" (blue
# 30,144,255 on the launcher's dark 24,26,32. No game or Bandai artwork in
# it. The .ico is committed; this script is how it was made (run it again only to change the mark):
#   powershell -File ar\make-icon.ps1 [-Out <file.ico>] [-Preview <file.png>]
# Every frame (16, 32, 48, 256 px) is a 32-bit DIB with alpha, none is PNG: .NET Framework's System.Drawing.Icon (the
# windows' title-bar icon in Windows PowerShell 5.1) throws on a PNG frame, the shell reads both.
param([string]$Out = (Join-Path $PSScriptRoot 'aether-ar.ico'), [string]$Preview)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$blue = [System.Drawing.Color]::FromArgb(30, 144, 255)
$dark = [System.Drawing.Color]::FromArgb(24, 26, 32)

function Draw-Mark([int]$s) {
    $bmp = New-Object System.Drawing.Bitmap($s, $s, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'; $g.PixelOffsetMode = 'HighQuality'; $g.CompositingQuality = 'HighQuality'
    $g.Clear([System.Drawing.Color]::Transparent)
    # the ring: thicker on its own at the small sizes, so it still reads as a ring at 16 px
    $t = [Math]::Max(1.6, $s * 0.085)
    $inset = $t / 2 + 0.5
    $d = $s - 2 * $inset
    $brush = New-Object System.Drawing.SolidBrush($dark)
    $g.FillEllipse($brush, [single]$inset, [single]$inset, [single]$d, [single]$d); $brush.Dispose()
    $pen = New-Object System.Drawing.Pen($blue, [single]$t)
    $g.DrawEllipse($pen, [single]$inset, [single]$inset, [single]$d, [single]$d); $pen.Dispose()
    # "Æ" (one glyph, so it can be larger than the two letters were): its outline, scaled to a cap height and centred
    # on its real extent (not the font's line box)
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $fam = New-Object System.Drawing.FontFamily('Segoe UI')
    $path.AddString([string][char]0x00C6, $fam, [int][System.Drawing.FontStyle]::Bold, 100, (New-Object System.Drawing.PointF(0, 0)), [System.Drawing.StringFormat]::GenericTypographic)
    $b = $path.GetBounds()
    # (at 16 px the glyph's width is the limit: wider, it touched the ring)
    $capH = $s * $(if ($s -le 16) { 0.44 } elseif ($s -le 32) { 0.42 } else { 0.40 })
    $k = [Math]::Min($capH / $b.Height, ($s * $(if ($s -le 16) { 0.54 } else { 0.62 })) / $b.Width)
    $m = New-Object System.Drawing.Drawing2D.Matrix
    $m.Translate([single](($s - $b.Width * $k) / 2), [single](($s - $b.Height * $k) / 2))
    $m.Scale([single]$k, [single]$k)
    $m.Translate([single](-$b.X), [single](-$b.Y))
    $path.Transform($m)
    $tb = New-Object System.Drawing.SolidBrush($blue)
    $g.FillPath($tb, $path); $tb.Dispose(); $path.Dispose(); $m.Dispose(); $fam.Dispose()
    $g.Dispose()
    return $bmp
}

# one icon image: BITMAPINFOHEADER (height doubled), the BGRA rows bottom-up, then the 1-bit AND mask (1 = transparent)
function Dib-Bytes($bmp) {
    $w = $bmp.Width; $h = $bmp.Height
    $rect = New-Object System.Drawing.Rectangle(0, 0, $w, $h)
    $data = $bmp.LockBits($rect, 'ReadOnly', [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $px = New-Object byte[] ($data.Stride * $h)
    [System.Runtime.InteropServices.Marshal]::Copy($data.Scan0, $px, 0, $px.Length)
    $stride = $data.Stride; $bmp.UnlockBits($data)
    $maskRow = [int]([Math]::Ceiling($w / 32.0) * 4)
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    $bw.Write([int]40); $bw.Write([int]$w); $bw.Write([int]($h * 2)); $bw.Write([int16]1); $bw.Write([int16]32)
    $bw.Write([int]0); $bw.Write([int]($w * $h * 4 + $maskRow * $h)); $bw.Write([int]0); $bw.Write([int]0); $bw.Write([int]0); $bw.Write([int]0)
    for ($y = $h - 1; $y -ge 0; $y--) { $bw.Write($px, $y * $stride, $w * 4) }
    for ($y = $h - 1; $y -ge 0; $y--) {
        $row = New-Object byte[] $maskRow
        for ($x = 0; $x -lt $w; $x++) { if ($px[$y * $stride + $x * 4 + 3] -eq 0) { $row[$x -shr 3] = $row[$x -shr 3] -bor (0x80 -shr ($x -band 7)) } }
        $bw.Write($row)
    }
    $bw.Flush(); $bytes = $ms.ToArray(); $bw.Dispose()
    return ,$bytes
}

$sizes = 16, 32, 48, 256
$imgs = @(); $bmps = @()
foreach ($s in $sizes) { $bm = Draw-Mark $s; $bmps += $bm; $imgs += ,(Dib-Bytes $bm) }
$fs = [System.IO.File]::Create($Out)
$w = New-Object System.IO.BinaryWriter($fs)
$w.Write([int16]0); $w.Write([int16]1); $w.Write([int16]$sizes.Count)
$off = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $s = $sizes[$i]; $e = [byte]$(if ($s -ge 256) { 0 } else { $s })
    $w.Write($e); $w.Write($e); $w.Write([byte]0); $w.Write([byte]0); $w.Write([int16]1); $w.Write([int16]32)
    $w.Write([int]$imgs[$i].Length); $w.Write([int]$off); $off += $imgs[$i].Length
}
foreach ($b in $imgs) { $w.Write($b) }
$w.Dispose()

# the checks that matter: .NET Framework loads it (the windows set it with New-Object System.Drawing.Icon), and
# Windows' own loader finds every frame at its size (.NET Framework cannot pick the 256 one: it reads its size byte 0
# as 0, not 256)
$ic = New-Object System.Drawing.Icon($Out); $ic.Dispose()
Add-Type -Namespace AetherIcon -Name U -MemberDefinition '[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr LoadImage(IntPtr hinst, string name, uint type, int cx, int cy, uint load); [DllImport("user32.dll")] public static extern bool DestroyIcon(IntPtr h);'
function Load-Frame([int]$s) {   # (IMAGE_ICON, LR_LOADFROMFILE)
    $h = [AetherIcon.U]::LoadImage([IntPtr]::Zero, $Out, 1, $s, $s, 0x10)
    if ($h -eq [IntPtr]::Zero) { throw "Windows could not load the $s px frame" }
    $i = [System.Drawing.Icon]::FromHandle($h); $bm = $i.ToBitmap(); [void][AetherIcon.U]::DestroyIcon($h)
    if ($bm.Width -ne $s) { throw "the $s px frame came back as $($bm.Width) px" }
    return $bm
}
foreach ($s in $sizes) { (Load-Frame $s).Dispose() }
"icon: $Out ({0:N0} bytes; frames {1})" -f (Get-Item -LiteralPath $Out).Length, ($sizes -join '/')

if ($Preview) {   # every frame as Windows loads it from the file, at its own size, on a light and a dark strip
    $pv = New-Object System.Drawing.Bitmap(400, 560)
    $g = [System.Drawing.Graphics]::FromImage($pv)
    $g.Clear([System.Drawing.Color]::FromArgb(240, 240, 240))
    $g.FillRectangle((New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(32, 32, 32))), 0, 280, 400, 280)
    $frames = @(foreach ($s in $sizes) { Load-Frame $s })
    foreach ($band in 0, 280) {
        $x = 12
        for ($i = 0; $i -lt 3; $i++) { $g.DrawImageUnscaled($frames[$i], $x, $band + 12); $x += $frames[$i].Width + 12 }
        $g.DrawImageUnscaled($frames[3], 136, $band + 12)
    }
    $g.Dispose(); $pv.Save($Preview, [System.Drawing.Imaging.ImageFormat]::Png); $pv.Dispose()
    foreach ($fr in $frames) { $fr.Dispose() }
    "preview: $Preview"
}
foreach ($bm in $bmps) { $bm.Dispose() }
