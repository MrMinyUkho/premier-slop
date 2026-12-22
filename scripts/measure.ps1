# Repeats the built-in bench and prints medians. Usage: scripts\measure.ps1 -File testdata\clip1_multitrack.mp4 [-Mpv 'hwdec=no']
param([string]$File = 'testdata\clip1_multitrack.mp4', [int]$Runs = 3, [string[]]$Mpv = @(), [switch]$StartOnly, [switch]$NoWarmUp, [string]$Label = '')
$root = Split-Path $PSScriptRoot -Parent
$exe = "$root\build\release\premier-slop.exe"
$file = (Resolve-Path -LiteralPath $File).Path
$data = Join-Path $env:TEMP "premier-slop-measure-$PID"
$old = $env:PREMIER_SLOP_DATA_DIR; $env:PREMIER_SLOP_DATA_DIR = $data
$all = @{}
try {
    foreach ($i in 1..$Runs) {
        $extra = ($Mpv | ForEach-Object { "--mpv $_" }) -join ' '
        if ($NoWarmUp) { $extra += ' --no-warm-up' }
        $mode = if ($StartOnly) { "--shot `"$data\shot.png`"" } else { '--bench' }
        $p = Start-Process $exe "$mode $extra `"$file`"" -PassThru; $null = $p.Handle
        if (-not $p.WaitForExit(60000)) { $p.Kill(); throw 'the player did not finish' }
        $log = Get-Content "$data\log.txt" -Encoding utf8
        $first = ($log | Select-String 'first frame: .* ([\d.]+) ms after process start' | Select-Object -First 1).Matches[0].Groups[1].Value
        $all['start'] += @([double]::Parse($first, [cultureinfo]::InvariantCulture))
        if (-not $StartOnly) {
            $j = Get-Content "$data\bench.json" -Raw | ConvertFrom-Json
            foreach ($k in $j.PSObject.Properties | Where-Object Name -ne 'cold_start_first_frame') {
                $all[$k.Name] += @($k.Value.median)
                if ($k.Value.timeouts) { Write-Warning "$($k.Name): $($k.Value.timeouts) timeouts" }
            }
        }
    }
} finally { $env:PREMIER_SLOP_DATA_DIR = $old; Remove-Item -Recurse -Force $data -ErrorAction SilentlyContinue }
$row = foreach ($k in $all.Keys | Sort-Object) { $v = $all[$k] | Sort-Object; '{0}={1:N0}' -f $k, $v[[int][math]::Floor($v.Count / 2)] }
"{0,-28} {1}" -f $Label, ($row -join '  ')
