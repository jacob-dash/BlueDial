param([switch]$Diagnose, [switch]$ProbeConnection)
$ErrorActionPreference = 'Stop'
$app = Join-Path $PSScriptRoot 'app/BlueDial.exe'
if (-not (Test-Path -LiteralPath $app)) { & (Join-Path $PSScriptRoot 'build.ps1') }
try {
    $package = Get-AppxPackage -Name Local.BlueDial
    [xml]$manifest = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'app/AppxManifest.xml') -Raw
    $expectedVersion = [version]$manifest.Package.Identity.Version
    if (-not $package -or [version]$package.Version -lt $expectedVersion) {
        Add-AppxPackage -Register (Join-Path $PSScriptRoot 'app/AppxManifest.xml')
        $package = Get-AppxPackage -Name Local.BlueDial
    }
    if (-not $package) { throw 'App registration did not produce a package identity.' }
    if ($Diagnose -or $ProbeConnection) {
        # Activation with arguments uses the normal packaged identity via the app activation manager.
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
[ComImport,Guid("2e941141-7f97-4756-ba1d-9decde894a3d"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IActivation {
 [PreserveSig] int ActivateApplication([MarshalAs(UnmanagedType.LPWStr)]string app,[MarshalAs(UnmanagedType.LPWStr)]string args,int options,out uint pid);
}
public class BlueDialActivation {
 public static uint Run(string id, string arguments) {
 var obj=Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("45BA127D-10A8-46EA-8AB7-56EA9078943C")));
 uint pid; int result=((IActivation)obj).ActivateApplication(id,arguments,0,out pid);Marshal.ThrowExceptionForHR(result);return pid;
 }
}
'@
        $arguments = if ($ProbeConnection) { '--probe-connection' } else { '--diagnose' }
        $taskPid = [BlueDialActivation]::Run("$($package.PackageFamilyName)!App", $arguments)
        Write-Output "Diagnostics process: $taskPid"
    } else {
        Start-Process explorer.exe -ArgumentList "shell:AppsFolder\$($package.PackageFamilyName)!App"
    }
} catch {
    $registrationError = $_.Exception.Message
    $dataFolder = Join-Path $env:LOCALAPPDATA 'BlueDial'
    New-Item -ItemType Directory -Force -Path $dataFolder | Out-Null
    Set-Content -LiteralPath (Join-Path $dataFolder 'registration-error.txt') -Value $registrationError
    Write-Host "Windows could not register Phone for calling:`n$registrationError" -ForegroundColor Yellow
    if ($Diagnose) {
        Start-Process -FilePath $app -ArgumentList '--diagnose' -Wait
    } else {
        Add-Type -AssemblyName System.Windows.Forms
        $guidance = "Windows could not register Phone for calling. Error details were saved to:`n$dataFolder\registration-error.txt`n`nFor error 0x80073CFF: enable Developer Mode in Windows Settings, close all Phone windows, then run Start Phone.cmd again.`n`nOpen the Windows developer settings now?"
        $choice = [System.Windows.Forms.MessageBox]::Show($guidance, 'Phone - Windows setup required', 'YesNo', 'Information')
        if ($choice -eq [System.Windows.Forms.DialogResult]::Yes) {
            Start-Process 'ms-settings:developers'
        }
    }
}
