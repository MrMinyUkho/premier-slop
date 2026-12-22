# Windows entry point: .\bootstrap.ps1 [-Preset debug] [-Build]
param([ValidateSet('release', 'debug')][string]$Preset = 'release', [switch]$Build)
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) { throw 'cmake not found: winget install Kitware.CMake' }
. "$PSScriptRoot\scripts\msvc-env.ps1"
cmake "-DPRESET=$Preset" -P "$PSScriptRoot\bootstrap.cmake"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if ($Build) { & "$PSScriptRoot\scripts\build.ps1" -Preset $Preset; exit $LASTEXITCODE }
