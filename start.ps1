param([switch]$Diagnose, [switch]$ProbeConnection)
$ErrorActionPreference = 'Stop'
$app = Join-Path $PSScriptRoot 'app/BlueDial.exe'
if (-not (Test-Path -LiteralPath $app)) { & (Join-Path $PSScriptRoot 'build.ps1') }
try {
    $package = Get-AppxPackage -Name Local.BlueDial
    [xml]$manifest = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'app/AppxManifest.xml') -Raw
    $expectedVersion = [version]$manifest.Package.Identity.Version
    $appFolder = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot 'app')).Path.TrimEnd('\')
    $registeredFolder = if ($package -and $package.InstallLocation) { $package.InstallLocation.TrimEnd('\') } else { '' }
    $wrongLocation = $false
    if ($package) {
        # An empty InstallLocation means Windows can't find the registered folder any more; a
        # relative 'BlueDial.exe' would otherwise be tested against the current directory.
        $registeredExe = if ($registeredFolder) { Join-Path $registeredFolder 'BlueDial.exe' } else { '' }
        if (-not $registeredExe -or -not (Test-Path -LiteralPath $registeredExe)) {
            $wrongLocation = $true
        } elseif ($registeredFolder -ne $appFolder) {
            # Different spellings can name the same folder (junctions such as C:\Users\<alias>).
            # Only re-register when the registered folder really holds different files; removing
            # the package also drops Windows' calling registration for the phone.
            $sameFolder = $true
            foreach ($file in 'BlueDial.exe', 'AppxManifest.xml') {
                $a = Get-FileHash -LiteralPath (Join-Path $registeredFolder $file) -ErrorAction SilentlyContinue
                $b = Get-FileHash -LiteralPath (Join-Path $appFolder $file)
                if (-not $a -or $a.Hash -ne $b.Hash) { $sameFolder = $false }
            }
            $wrongLocation = -not $sameFolder
        }
    }
    if ($wrongLocation) {
        # The package was registered from a folder that moved or was deleted (0x80070002 on launch).
        Remove-AppxPackage -Package $package.PackageFullName
        $package = $null
    }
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
