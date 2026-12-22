# Packs the release build into build/premier-slop-<version>-win64.zip: the program, its DLLs and licenses.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$version = [regex]::Match((Get-Content "$root\CMakeLists.txt" -Raw), 'project\(premier-slop VERSION ([\d.]+)').Groups[1].Value
$name = "premier-slop-$version-win64"
$out = "$root\build\package\$name"
if (Test-Path "$root\build\package") { Remove-Item -Recurse -Force "$root\build\package" }
New-Item -ItemType Directory "$out\licenses" | Out-Null

$bin = "$root\build\release"
$dlls = 'libmpv-2', 'avcodec-*', 'avformat-*', 'avutil-*', 'swresample-*', 'swscale-*'
Copy-Item "$bin\premier-slop.exe" $out
foreach ($d in $dlls) {
    $files = @(Get-ChildItem "$bin\$d.dll")
    if ($files.Count -ne 1) { throw "expected one $d.dll, found $($files.Count)" }
    Copy-Item $files[0].FullName $out
}
Copy-Item "$root\LICENSE", "$root\README.md" $out
$deps = "$root\third_party\deps"
foreach ($d in 'ffmpeg', 'imgui', 'sdl3') {
    $file = Get-ChildItem "$deps\$d-*\*\LICENSE.txt" | Select-Object -First 1
    if (-not $file) { throw "no license of $d" }
    Copy-Item $file.FullName "$out\licenses\$d.txt"
}
$pins = Select-String -Path "$root\cmake\fetch.cmake" -Pattern '^\s+(https://\S+)' | ForEach-Object { '  ' + $_.Matches[0].Groups[1].Value }
@"
premier-slop $version is free software under the GNU GPL version 3, see LICENSE.
Source code: https://github.com/MrMinyUkho/premier-slop (tag v$version)

Third-party parts and the exact archives they come from:
$($pins -join "`r`n")

libmpv and FFmpeg are unmodified GPL builds, used as separate DLLs. Their source code:
  mpv     https://github.com/mpv-player/mpv
          built with https://github.com/shinchiro/mpv-winbuild-cmake
  FFmpeg  https://github.com/FFmpeg/FFmpeg
          built with https://github.com/BtbN/FFmpeg-Builds
miniaudio is in the public domain (or MIT-0).
"@ | Set-Content -Encoding utf8 "$out\licenses\THIRD-PARTY.txt"

$zip = "$root\build\$name.zip"
if (Test-Path $zip) { Remove-Item $zip }
# Compress-Archive of PowerShell 5.1 writes backslashes into the archive, tar of Windows does not.
& "$env:SystemRoot\System32\tar.exe" -a -c -f $zip -C "$root\build\package" $name
if ($LASTEXITCODE) { throw 'tar failed' }
'{0}  {1:N1} MB' -f $zip, ((Get-Item $zip).Length / 1MB)
'SHA-256 ' + (Get-FileHash $zip).Hash.ToLower()
