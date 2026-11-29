param([string]$OutputPath = 'app/BlueDial.exe')
$ErrorActionPreference = 'Stop'
$vswhere = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Install Visual Studio Build Tools with Desktop development with C++ and Windows SDK.' }
$developer = Join-Path $vs 'Common7/Tools/Launch-VsDevShell.ps1'
& $developer -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
Push-Location $PSScriptRoot
try {
    New-Item -ItemType Directory -Force -Path app,work | Out-Null
    & cl.exe /nologo /std:c++17 /EHsc /W4 /O2 /MT /DUNICODE /D_UNICODE src/main.cpp src/vendor/qrcode/qrcodegen.cpp /Fo:work/ "/Fe:$OutputPath" /link /SUBSYSTEM:WINDOWS windowsapp.lib user32.lib gdi32.lib shell32.lib ole32.lib uuid.lib Bthprops.lib gdiplus.lib dwmapi.lib comctl32.lib ws2_32.lib uxtheme.lib
    if ($LASTEXITCODE -ne 0) { throw 'C++ build failed.' }
} finally { Pop-Location }
