# Drives the editor in a real window with posted key messages: playback over cuts, editing, export.
# Works on a copy of a test clip, because the result is saved next to the source.
$ErrorActionPreference = 'Stop'
$Clip = 'clip1_multitrack.mp4'
$root = Split-Path $PSScriptRoot -Parent
$exe = "$root\build\release\premier-slop.exe"
$ffmpeg = (Get-ChildItem "$root\third_party\deps" -Recurse -Filter ffmpeg.exe | Select-Object -First 1).FullName
$work = Join-Path $env:TEMP "premier-slop-editor-$PID"
New-Item -ItemType Directory $work | Out-Null
$env:PREMIER_SLOP_DATA_DIR = $work
Copy-Item "$root\testdata\$Clip" "$work\$Clip"
$name = [IO.Path]::GetFileNameWithoutExtension($Clip)
$hash = (Get-FileHash "$work\$Clip").Hash
Add-Type -Namespace Ps -Name Win2 -MemberDefinition @"
[DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
[DllImport("user32.dll")] public static extern uint MapVirtualKeyW(uint c, uint t);
"@
$script:failed = 0
function Check($name, $ok, $detail = '') { if (-not $ok) { $script:failed++ }; '{0} {1} {2}' -f $(if ($ok) { 'ok  ' } else { 'FAIL' }), $name, $detail }
function Read-Log { try { $s = [IO.File]::Open("$work\log.txt", 'Open', 'Read', 'ReadWrite'); (New-Object IO.StreamReader $s).ReadToEnd() } catch { '' } finally { if ($s) { $s.Dispose() } } }
function Wait-Log($pattern, $sec = 5) { $t = [Diagnostics.Stopwatch]::StartNew(); while ($t.Elapsed.TotalSeconds -lt $sec) { if ((Read-Log) -match $pattern) { return $true }; Start-Sleep -Milliseconds 30 }; $false }
function Send($vk, $up) {
    $ext = if ($vk -in 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x2E) { 0x1000000 } else { 0 }
    $l = 1 -bor ([Ps.Win2]::MapVirtualKeyW($vk, 0) -shl 16) -bor $ext
    if ($up) { [void][Ps.Win2]::PostMessageW($p.MainWindowHandle, 0x101, [IntPtr]$vk, [IntPtr](0xC0000000L -bor $l)) }
    else { [void][Ps.Win2]::PostMessageW($p.MainWindowHandle, 0x100, [IntPtr]$vk, [IntPtr]$l) }
}
function Key([int]$vk, [int]$wait = 150, [switch]$Ctrl) {
    if ($Ctrl) { Send 0x11 $false }
    Send $vk $false; Send $vk $true
    if ($Ctrl) { Send 0x11 $true }
    Start-Sleep -Milliseconds $wait
}
function Cpu($sec) { $p.Refresh(); $a = $p.TotalProcessorTime; Start-Sleep $sec; $p.Refresh(); ($p.TotalProcessorTime - $a).TotalMilliseconds / ($sec * 10) }
function Last-Edit { [regex]::Matches((Read-Log), 'editor: ([a-z ]+): (\d+) pieces, (\d+) us, cursor (\d+)') | Select-Object -Last 1 }

try {
    $p = Start-Process $exe "`"$work\$Clip`"" -PassThru; $null = $p.Handle
    [void](Wait-Log 'first frame' 10); $p.Refresh(); Start-Sleep -Milliseconds 700
    Key 0x45; Check 'E opens the editor' (Wait-Log 'editor: first frame') ([regex]::Match((Read-Log), 'editor: first frame.*').Value)
    [void](Wait-Log 'encoders checked' 15)
    Key 0x24 400                                                    # Home
    # On battery the screen may be updated less often, so shown frames are compared with updates.
    # A screen faster than 60 Hz updates more often than there are frames: 10 s of the clip have 600.
    # Cuts: 5..10 s, 15..20 s and everything after 25 s. (Shift cannot be posted: SDL asks the real keyboard.)
    Key 0x27 400; Key 0x53; Check 'S splits at 5 s' ((Last-Edit).Value -match 'split: 2 pieces, 30000000 us, cursor 5000000')
    Key 0x27 400; Key 0x53; Key 0x2E                                # the piece after the split is selected
    Check 'Delete removes the selection' ((Last-Edit).Value -match 'remove: 2 pieces, 10000000 us')
    Key 0x5A 200 -Ctrl; Check 'Ctrl+Z brings it back' ((Last-Edit).Value -match 'undo: 3 pieces, 30000000 us')
    Key 0x59 200 -Ctrl; Check 'Ctrl+Y repeats' ((Last-Edit).Value -match 'redo: 2 pieces, 10000000 us')
    Key 0x5A 200 -Ctrl; Key 0x24 300; Key 0x27 400; Key 0x2E
    Check 'Delete removes the piece under the cursor' ((Last-Edit).Value -match 'remove: 2 pieces, 25000000 us, cursor 10000000')
    Key 0x27 400; Key 0x53; Key 0x27 400; Key 0x53; Key 0xBC 300; Key 0xBE 300
    Key 0x5A 200 -Ctrl; Key 0x25 400; Key 0x2E                      # keep 20 s unsplit, drop what is under the cursor
    Check 'edits after undo' ((Last-Edit).Value -match 'remove: 2 pieces') (Last-Edit).Value
    Key 0x5A 200 -Ctrl; Key 0x24 300; Key 0x27 400; Key 0x27 400; Key 0x27 400; Key 0x4F
    Check 'O trims the end' ((Last-Edit).Value -match 'trim after: 3 pieces, 15000000 us, cursor 20000000') (Last-Edit).Value
    Key 0x27 400; Key 0x24 300; Key 0x27 400; Key 0xBC 400          # one frame before the first cut
    Key 0x20 0; $cpu = Cpu 6; [void](Wait-Log 'played, \d+' 8)
    $played = [regex]::Match((Read-Log), 'played, (\d+) frames shown, (\d+) late, clock: (\w+), (\d+) updates.*')
    Check 'plays over the cut to the end' ($played.Success -and [int]$played.Groups[1].Value -ge 0.94 * [Math]::Min(600, [int]$played.Groups[4].Value) -and [int]$played.Groups[4].Value -gt 400 -and [int]$played.Groups[2].Value -le 4) ("{0}; CPU {1:N0}% of one core" -f $played.Value, $cpu)
    Start-Sleep -Seconds 3
    $cpu = [Math]::Min((Cpu 1), (Cpu 1)); Check 'idle while paused' ($cpu -lt 2) ('CPU {0:N1}%' -f $cpu)

    Key 0x45 700; Key 0x45 600                                      # leave and come back: the edits are still there
    Key 0x45 0 -Ctrl
    Check 'Ctrl+E exports' (Wait-Log 'export: \w+ done|export failed' 40) ([regex]::Match((Read-Log), 'export: \w+ done.*|export failed.*').Value)
    $out = "$work\${name}_cut.mp4"
    Check 'the file is next to the source' (Test-Path $out)
    if (Test-Path $out) {
        $info = & cmd /c "`"$ffmpeg`" -hide_banner -i `"$out`" -map 0:v -f null - 2>&1" | Out-String
        $frames = [regex]::Matches($info, 'frame=\s*(\d+)') | Select-Object -Last 1
        Check '15 s, 900 frames' ($frames.Groups[1].Value -eq '900' -and $info -match 'Duration: 00:00:15\.0') ($frames.Value + ' ' + [regex]::Match($info, 'Duration: [\d:.]+').Value)
    }
    Check 'the source is unchanged' ((Get-FileHash "$work\$Clip").Hash -eq $hash)
    # Volume only: undo all cuts, add a key on the first track, export again. The video must be copied.
    foreach ($i in 1..12) { Key 0x5A 60 -Ctrl }
    Check 'all cuts are undone' ((Last-Edit).Value -match 'undo: 1 pieces, 30000000 us') (Last-Edit).Value
    Key 0x24 300; Key 0x27 300; Key 0x4B; Check 'K adds a volume key' ((Read-Log) -match 'track 1: 0\.0 dB, 1 keys')
    Key 0x27 300; Key 0x4B; Key 0x2E; Check 'Delete removes the key, not the piece' (((Read-Log) -split "`n" | Select-String 'editor: track 1').Line[-1] -match '1 keys' -and (Last-Edit).Value -match 'undo: 1 pieces')
    # M starts drawing a hidden area, Esc then cancels only that and leaves the editor open.
    $edits = ([regex]::Matches((Read-Log), 'editor: undo')).Count
    Key 0x4D; Key 0x1B 300; Key 0x5A 200 -Ctrl; Key 0x59 200 -Ctrl
    Check 'Esc cancels drawing, the editor stays' (([regex]::Matches((Read-Log), 'editor: undo')).Count -eq $edits + 1)
    Key 0x45 0 -Ctrl
    Check 'volume only: the video is copied' (Wait-Log 'export: copy done' 20) ([regex]::Match((Read-Log), 'export: copy done.*').Value)
    Check 'the second file gets a number' (Test-Path "$work\${name}_cut 2.mp4")
    Key 0x1B 500
    [void]$p.CloseMainWindow(); Check 'clean exit' ($p.WaitForExit(6000) -and $p.ExitCode -eq 0)
    $e = (Read-Log) -split "`n" | Select-String '^\s*[\d.]+ (error|warn) '; "log warnings and errors: $($e.Count)"; $e
    [regex]::Matches((Read-Log), 'editor: exact seek ([\d.]+)') | ForEach-Object { [double]$_.Groups[1].Value } | Sort-Object | ForEach-Object -Begin { $v = @() } -Process { $v += $_ } -End { 'exact seek: median {0} ms, max {1} ms, n {2}' -f $v[[int]($v.Count / 2)], $v[-1], $v.Count }
} finally {
    if ($p -and -not $p.HasExited) { $p.Kill(); $p.WaitForExit(2000) | Out-Null }
    if ($script:failed) { Copy-Item "$work\log.txt" "$root\build\editor-check.log" -ErrorAction SilentlyContinue }
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
if ($script:failed) { "$($script:failed) check(s) FAILED, log: build\editor-check.log"; exit 1 } else { 'editor checks passed' }
