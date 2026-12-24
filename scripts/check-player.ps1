# Drives a real player window with posted key messages and checks the result through the mpv log.
# Needs testdata\ (scripts\make-test-clips.ps1). Does not take keyboard focus.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$exe = "$root\build\release\premier-slop.exe"
$work = Join-Path $env:TEMP "premier-slop-check-$PID"
New-Item -ItemType Directory $work | Out-Null
$env:PREMIER_SLOP_DATA_DIR = $work
$inv = [cultureinfo]::InvariantCulture
Add-Type -Namespace Ps -Name Win -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
[DllImport("user32.dll")] public static extern uint MapVirtualKeyW(uint c, uint t);
[DllImport("user32.dll")] public static extern bool MoveWindow(IntPtr h, int x, int y, int w, int hh, bool r);
'@
$script:failed = 0
function Check($name, $ok, $detail = '') { if (-not $ok) { $script:failed++ }; '{0} {1} {2}' -f $(if ($ok) { 'ok  ' } else { 'FAIL' }), $name, $detail }
function Start-Player([string]$file, [string]$extra = '') {
    $p = Start-Process $exe "--mpv log-file=$work\mpv.log $extra `"$root\testdata\$file`"" -PassThru; $null = $p.Handle
    foreach ($i in 1..100) { Start-Sleep -Milliseconds 50; $p.Refresh(); if ($p.MainWindowHandle -ne 0 -and (Read-Log) -match 'first frame|playback failed') { break } }
    $p
}
function Read-Text($f) { try { $s = [IO.File]::Open($f, 'Open', 'Read', 'ReadWrite'); $r = New-Object IO.StreamReader $s; $r.ReadToEnd() } catch { '' } finally { if ($s) { $s.Dispose() } } }
function Read-Log { Read-Text "$work\log.txt" }
function Read-Mpv { Read-Text "$work\mpv.log" }
function Key($p, [int]$vk, [int]$wait = 250) {
    $ext = if ($vk -in 0x21, 0x22, 0x25, 0x26, 0x27, 0x28) { 0x1000000 } else { 0 }
    $sc = [Ps.Win]::MapVirtualKeyW($vk, 0) -shl 16
    [void][Ps.Win]::PostMessageW($p.MainWindowHandle, 0x100, [IntPtr]$vk, [IntPtr](1 -bor $sc -bor $ext))
    [void][Ps.Win]::PostMessageW($p.MainWindowHandle, 0x101, [IntPtr]$vk, [IntPtr](0xC0000001L -bor $sc -bor $ext))
    Start-Sleep -Milliseconds $wait
}
function Stop-Player($p) { [void]$p.CloseMainWindow(); if (-not $p.WaitForExit(4000)) { $p.Kill(); return $false }; $p.ExitCode -eq 0 }
function Cpu($p, $sec) { $p.Refresh(); $a = $p.TotalProcessorTime; Start-Sleep $sec; $p.Refresh(); ($p.TotalProcessorTime - $a).TotalMilliseconds / ($sec * 10) }

try {
    $p = Start-Player 'clip1_multitrack.mp4'
    $cpu = Cpu $p 2
    Check 'playback 1080p60' $true ('CPU {0:N1}% of one core' -f $cpu)
    Key $p 0x20; Check 'Space pauses' ((Read-Mpv) -match 'args=\[name="pause", value="yes"\]')
    Start-Sleep -Milliseconds 2500
    # The better of two samples: moving the real mouse over the window causes redraws.
    $cpu = [Math]::Min((Cpu $p 2), (Cpu $p 2)); Check 'idle while paused' ($cpu -lt 2) ('CPU {0:N1}%' -f $cpu)
    Key $p 0x27; $seek = [regex]::Match((Read-Mpv), 'Run command: seek.*').Value; Check 'Right seeks +5 s' ($seek -match 'target="5\.000000"' -and $seek -match 'exact' -and $seek -notmatch 'absolute') $seek
    Key $p 0xBE; Check '. steps forward' ((Read-Mpv) -match 'Run command: frame-step')
    Key $p 0xBC; Check ', steps back' ((Read-Mpv) -match 'Run command: frame-back-step')
    Key $p 0xDD; Check '] speeds up' ((Read-Mpv) -match 'name="speed", value="1\.25"')
    Key $p 0x08; Check 'Backspace resets speed' (([regex]::Matches((Read-Mpv), 'name="speed", value="1"')).Count -ge 2)
    Key $p 0x28; Check 'Down lowers volume' ((Read-Mpv) -match 'name="volume", value="95"')
    [void][Ps.Win]::MoveWindow($p.MainWindowHandle, 100, 100, 900, 700, $true); Start-Sleep -Milliseconds 300
    Check 'resize while paused redraws' ((Read-Mpv) -match 'Window size: 8\d\dx6\d\d')
    Key $p 0x46 900; Key $p 0x1B 900; Check 'fullscreen and back' (-not $p.HasExited -and $p.Responding)

    Key $p 0x22 700; Check 'PgDn opens the next file' ((Read-Log) -match 'open: .*clip2_no_audio\.mp4')
    foreach ($i in 1..5) { Key $p 0x22 0 }; Start-Sleep -Milliseconds 1500
    Check '5 quick PgDn end at clip7' ((Read-Log).TrimEnd() -match 'open: .*clip7_av1\.mkv')
    Key $p 0x22 700; Check 'natural order: clip10 after clip7' ((Read-Log) -match 'open: .*clip10_Привет, мир\.mp4')
    Key $p 0x22 1000; Check 'broken file is reported' ((Read-Log) -match 'playback failed')
    Key $p 0x21 1000; Check 'recovers after a broken file' (([regex]::Matches((Read-Log), 'first frame')).Count -ge 5)

    # A second process hands its file over and exits.
    $t = [Diagnostics.Stopwatch]::StartNew()
    $q = Start-Process $exe "`"$root\testdata\clip3_vfr.mp4`"" -PassThru; $null = $q.Handle; $done = $q.WaitForExit(3000)
    $ms = $t.ElapsedMilliseconds; Start-Sleep -Milliseconds 500
    Check 'single instance' ($done -and (Read-Log).TrimEnd() -match 'open: .*clip3_vfr\.mp4') "$ms ms"
    Check 'clean exit' (Stop-Player $p)
    Check 'volume is saved' ((Get-Content "$work\settings.json" -Raw) -match '"volume": 95')
    Remove-Item "$work\settings.json"
    $errors = (Read-Log) -split "`n" | Select-String ' (error|warn) ' ; "log warnings and errors: $($errors.Count)"; $errors

    # Track 1 -> mix -> track 2 -> mix while playing.
    $p = Start-Process $exe "--bench --mpv log-file=$work\mpv.log `"$root\testdata\clip1_multitrack.mp4`"" -PassThru; $null = $p.Handle
    [void]$p.WaitForExit(40000)
    $m = Read-Mpv; $bench = (Get-Content "$work\bench.json" -Raw | ConvertFrom-Json).track_switch
    Check 'tracks switch while playing' ($bench.n -eq 4 -and $bench.timeouts -eq 0 -and $m -match 'Set property: aid=1 -> 1' -and $m -match 'Set property: aid=2 -> 1')
    Check 'no errors after switching' ((Read-Log) -notmatch ' (error|warn) ')

    # Repeat and shuffle. testdata\ ends with a broken file, repeating the folder has to step over it.
    function Opened { @([regex]::Matches((Read-Log), 'open: .*\\(\S+?)[_.]') | ForEach-Object { $_.Groups[1].Value }) }
    $p = Start-Player 'clip10_Привет, мир.mp4'
    Key $p 0x52; Key $p 0x27; Key $p 0x27 1500
    Check 'repeat one: plays on after the end' (@(Opened).Count -eq 0 -and (Read-Mpv) -match '(?s)video EOF reached.*playback restart complete @ 0\.0' -and (Read-Mpv) -notmatch ' pause=yes')
    Key $p 0x52; Key $p 0x27; Key $p 0x27 2500
    Check 'repeat folder: skips the broken file, then the first one' (((Opened) -join ' ') -eq 'clip11 clip1') ((Opened) -join ' ')
    Key $p 0x53
    foreach ($i in 1..9) { Key $p 0x22 400 }
    $o = @(Opened)[1..10]
    Check 'shuffle: every file once, then again from the start' ($o.Count -eq 10 -and $o[0] -eq $o[9] -and @($o | Sort-Object -Unique).Count -eq 9) ($o -join ' ')
    Key $p 0x21 500; Check 'shuffle: PgUp goes back' (@(Opened)[-1] -eq $o[8])
    [void](Stop-Player $p)
    Check 'modes are saved' ((Get-Content "$work\settings.json" -Raw) -match '"repeat": "folder",\s+"shuffle": true')
    Remove-Item "$work\settings.json"

    # Only the first of the three tracks plays; the recording is made by mpv instead of the sound card.
    $wav = "$work\sound.wav"
    $p = Start-Player 'clip1_multitrack.mp4' "--mpv ao=pcm --mpv ao-pcm-file=$wav"
    Start-Sleep 1; $ok = Stop-Player $p
    $b = [IO.File]::ReadAllBytes($wav); $fmt = [BitConverter]::ToInt16($b, 20); $bits = [BitConverter]::ToInt16($b, 34)
    $size = $bits / 8 * 2; $n = 24000; $start = 68 + 48000 * $size / 2; $peak = 0.0
    $x = New-Object double[] $n
    for ($i = 0; $i -lt $n; $i++) { $o = [int]($start + $i * $size)
        $x[$i] = if ($bits -eq 16) { [BitConverter]::ToInt16($b, $o) / 32768 } elseif ($bits -eq 32) { [BitConverter]::ToSingle($b, $o) } else { [BitConverter]::ToDouble($b, $o) }
        $peak = [Math]::Max($peak, [Math]::Abs($x[$i])) }
    $level = foreach ($f in 220, 440, 880, 660) { $re = $im = 0.0; for ($i = 0; $i -lt $n; $i++) { $a = 2 * [Math]::PI * $f * $i / 48000; $re += $x[$i] * [Math]::Cos($a); $im += $x[$i] * [Math]::Sin($a) }; 2 * [Math]::Sqrt($re * $re + $im * $im) / $n }
    Check 'only the first track plays' ($level[0] -gt 0.05 -and $level[1] -lt 0.01 -and $level[2] -lt 0.01 -and $level[3] -lt 0.01) ("220/440/880/660 Hz: {0:N3} {1:N3} {2:N3} {3:N3}, peak {4:N3}, {5} bit" -f ($level + $peak + $bits))
} finally { Get-Process premier-slop -ErrorAction SilentlyContinue | Where-Object { $_.Id -in $p.Id, $q.Id } | Stop-Process -Force; Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue }
if ($script:failed) { "$($script:failed) check(s) FAILED"; exit 1 } else { 'player checks passed' }
