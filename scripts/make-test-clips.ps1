# Generates the clips described in AGENTS.md section 14 into testdata\. Existing clips are kept.
param([string]$Ffmpeg)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $Ffmpeg) { 
    $Ffmpeg = Get-ChildItem "$root\third_party\deps\ffmpeg-*\*\bin\ffmpeg.exe" | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $Ffmpeg -or -not (Test-Path $Ffmpeg)) { throw 'ffmpeg not found, run bootstrap.ps1 first' }
$out = "$root\testdata"
New-Item -ItemType Directory -Force $out | Out-Null

function Sine($f, $d) { "-f lavfi -i sine=frequency=${f}:sample_rate=48000:duration=$d" }
$v30 = '-f lavfi -i testsrc2=size=1920x1080:rate=60:duration=30'
$a30 = "$(Sine 220 30) $(Sine 440 30) $(Sine 880 30)"
$maps = '-map 0:v -map 1:a -map 2:a -map 3:a'
$x264 = '-c:v libx264 -preset veryfast -pix_fmt yuv420p'
$aac = '-c:a aac -ac 2'
$mp4names = '-metadata:s:a:0 handler_name=Game -metadata:s:a:1 handler_name=Mic -metadata:s:a:2 handler_name=Chat'
$mkvnames = '-metadata:s:a:0 title=Game -metadata:s:a:1 title=Mic -metadata:s:a:2 title=Chat'

$clips = [ordered]@{
    'clip1_multitrack.mp4'    = "$v30 $a30 $maps $x264 -g 60 $aac $mp4names"
    'clip2_no_audio.mp4'      = "-f lavfi -i testsrc2=size=1920x1080:rate=60:duration=10 $x264 -g 60"
    # Every third frame of the second half is dropped, so the frame duration changes mid-file.
    'clip3_vfr.mp4'           = "-f lavfi -i testsrc2=size=1280x720:rate=60:duration=10 $(Sine 440 10) -vf select='lt(t\,5)+gt(mod(n\,3)\,0)' -fps_mode vfr $x264 -g 60 $aac"
    # The second track starts 2 s later than the first one.
    'clip4_shifted_audio.mkv' = "-f lavfi -i testsrc2=size=1280x720:rate=60:duration=10 $(Sine 220 10) -itsoffset 2 $(Sine 880 8) -map 0:v -map 1:a -map 2:a $x264 -g 60 $aac"
    'clip5_long_gop.mp4'      = "$v30 $(Sine 440 30) $x264 -g 600 -keyint_min 600 -sc_threshold 0 $aac"
    'clip6_hevc_21x9.mkv'     = "-f lavfi -i testsrc2=size=2560x1080:rate=60:duration=10 $(Sine 220 10) $(Sine 440 10) $(Sine 880 10) $maps -c:v libx265 -preset ultrafast -x265-params log-level=error -pix_fmt yuv420p -g 60 $aac $mkvnames"
    'clip7_av1.mkv'           = "-f lavfi -i testsrc2=size=1920x1080:rate=60:duration=10 $(Sine 220 10) $(Sine 440 10) -map 0:v -map 1:a -map 2:a -c:v libsvtav1 -preset 12 -pix_fmt yuv420p -g 60 $aac"
}
$names = @($clips.Keys) + 'clip10_Привет, мир.mp4', 'clip11_broken.mp4'

$env:SVT_LOG = '1'  # errors only
$jobs = foreach ($name in $clips.Keys) {
    if (Test-Path -LiteralPath "$out\$name") { continue }
    # Written under a temporary name: an interrupted run must not leave a half-made clip.
    $ext = [IO.Path]::GetExtension($name)
    $tmp = "$out\$name.tmp$ext"
    $p = Start-Process $Ffmpeg "-y -v error -threads 4 $($clips[$name]) `"$tmp`"" -NoNewWindow -PassThru
    $null = $p.Handle  # keeps ExitCode available after exit
    [pscustomobject]@{ Name = $name; Tmp = $tmp; Process = $p }
}
$failed = @()
foreach ($j in $jobs) {
    $j.Process.WaitForExit()
    if ($j.Process.ExitCode -eq 0) { Move-Item -LiteralPath $j.Tmp "$out\$($j.Name)" } else { $failed += $j.Name }
}
if ($failed) { throw "ffmpeg failed: $($failed -join ', ')" }

Copy-Item "$out\clip2_no_audio.mp4" "$out\$($names[-2])"
[IO.File]::WriteAllBytes("$out\clip11_broken.mp4", (1..200000 | ForEach-Object { [byte](($_ * 7919) % 251) }))
Get-ChildItem $out | Format-Table Name, Length
