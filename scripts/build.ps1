# Builds the project with MSVC + Ninja. Usage: scripts\build.ps1 [-Preset debug] [-Test]
param([ValidateSet('release', 'debug')][string]$Preset = 'release', [switch]$Test)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\msvc-env.ps1"
Push-Location (Split-Path $PSScriptRoot -Parent)
try {
    if (-not (Test-Path "build\$Preset\build.ninja")) {
        cmake --preset $Preset; if ($LASTEXITCODE) { exit $LASTEXITCODE }
    }
    cmake --build --preset $Preset; if ($LASTEXITCODE) { exit $LASTEXITCODE }
    if ($Test) { ctest --preset $Preset -j 3; exit $LASTEXITCODE }
} finally { Pop-Location }
