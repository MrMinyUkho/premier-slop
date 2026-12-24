# Makes assets\premier-slop.ico from assets\Icon.png. Run it after the picture changes; the .ico is kept in git.
# Up to 32 px only the middle of the picture is used (play and lightning): the rest is unreadable there.
param([string]$Preview)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$assets = "$(Split-Path $PSScriptRoot -Parent)\assets"
$src = New-Object Drawing.Bitmap "$assets\Icon.png"
$whole = New-Object Drawing.Rectangle 273, 273, 1502, 1502   # without the empty margins
$middle = New-Object Drawing.Rectangle 716, 398, 700, 700

function Draw([int]$n) {
    $b = New-Object Drawing.Bitmap $n, $n, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($b)
    $g.InterpolationMode = 'HighQualityBicubic'; $g.PixelOffsetMode = 'HighQuality'; $g.SmoothingMode = 'AntiAlias'
    if ($n -gt 32) {
        $g.DrawImage($src, (New-Object Drawing.Rectangle 0, 0, $n, $n), $whole, 'Pixel')
    } else {
        $m = New-Object Drawing.Bitmap $n, $n, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $h = [Drawing.Graphics]::FromImage($m); $h.InterpolationMode = 'HighQualityBicubic'; $h.PixelOffsetMode = 'HighQuality'
        $a = New-Object Drawing.Imaging.ImageAttributes; $a.SetWrapMode('TileFlipXY')
        $h.DrawImage($src, (New-Object Drawing.Rectangle 0, 0, $n, $n), $middle.X, $middle.Y, $middle.Width, $middle.Height, 'Pixel', $a); $h.Dispose()
        $d = $n * 0.45; $p = New-Object Drawing.Drawing2D.GraphicsPath
        $p.AddArc(0, 0, $d, $d, 180, 90); $p.AddArc($n - $d, 0, $d, $d, 270, 90)
        $p.AddArc($n - $d, $n - $d, $d, $d, 0, 90); $p.AddArc(0, $n - $d, $d, $d, 90, 90); $p.CloseFigure()
        $g.FillPath((New-Object Drawing.TextureBrush $m), $p)
    }
    $g.Dispose(); $b
}
function Encode($b) {
    $out = New-Object IO.MemoryStream; $n = $b.Width
    if ($n -eq 256) { $b.Save($out, [Drawing.Imaging.ImageFormat]::Png); return , $out.ToArray() }
    $w = New-Object IO.BinaryWriter $out
    $w.Write([int]40); $w.Write([int]$n); $w.Write([int](2 * $n)); $w.Write([int16]1); $w.Write([int16]32)
    foreach ($i in 1..6) { $w.Write([int]0) }
    for ($y = $n - 1; $y -ge 0; $y--) { for ($x = 0; $x -lt $n; $x++) { $w.Write($b.GetPixel($x, $y).ToArgb()) } }
    $w.Write((New-Object byte[] ([Math]::Ceiling($n / 32) * 4 * $n)))   # empty mask, alpha is used
    , $out.ToArray()
}

$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
$pictures = @($sizes | ForEach-Object { Draw $_ })
$data = @($pictures | ForEach-Object { , (Encode $_) })
$file = New-Object IO.MemoryStream; $w = New-Object IO.BinaryWriter $file
$w.Write([int16]0); $w.Write([int16]1); $w.Write([int16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $w.Write([byte]($sizes[$i] % 256)); $w.Write([byte]($sizes[$i] % 256)); $w.Write([int16]0)
    $w.Write([int16]1); $w.Write([int16]32); $w.Write([int]$data[$i].Length); $w.Write([int]$offset)
    $offset += $data[$i].Length
}
foreach ($d in $data) { $w.Write([byte[]]$d) }
[IO.File]::WriteAllBytes("$assets\premier-slop.ico", $file.ToArray())
"premier-slop.ico: $($file.Length) bytes, sizes $sizes"
if ($Preview) {
    $b = New-Object Drawing.Bitmap 1100, 420; $g = [Drawing.Graphics]::FromImage($b); $g.Clear('White'); $g.FillRectangle([Drawing.Brushes]::Black, 0, 210, 1100, 210)
    $g.InterpolationMode = 'NearestNeighbor'; $g.PixelOffsetMode = 'Half'
    foreach ($y in 0, 210) { $x = 5; foreach ($p in $pictures) { $z = [Math]::Max(1, [Math]::Floor(100 / $p.Width)) * $p.Width; if ($z -gt 200) { $z = 200 }; $g.DrawImage($p, $x, $y + 5, $z, $z); $x += $z + 8 } }
    $b.Save($Preview)
}
