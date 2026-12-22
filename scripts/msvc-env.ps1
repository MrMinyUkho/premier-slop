# Dot-source: puts the MSVC x64 toolchain into the current PowerShell environment.
if (-not $env:VSCMD_VER) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { throw 'Visual Studio or Build Tools with C++ are required' }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'The MSVC C++ x64 component is not installed' }
    cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>nul && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
    }
}
# Ninja finds header dependencies by parsing localized cl.exe output: the encoding must be the same
# while configuring and while building, otherwise header changes would not trigger a rebuild.
$env:VSLANG = '1033'
[Console]::OutputEncoding = New-Object Text.UTF8Encoding $false