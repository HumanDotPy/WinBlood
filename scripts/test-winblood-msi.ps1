#Requires -Version 7.2
param(
    [Parameter(Mandatory)][string]$Msi,
    [Parameter(Mandatory)][string]$Payload,
    [Parameter(Mandatory)][string]$Version
)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot
$dir=Join-Path "$root\.blood" "inspect-$([guid]::NewGuid())"
& "$root\.blood\wix\wix.exe" msi decompile $Msi -x $dir -o "$dir.wxs" -sui
if($LASTEXITCODE){throw 'Could not extract MSI'}
[xml]$xml=Get-Content "$dir.wxs" -Raw
$package=$xml.Wix.Package
if($package.Version -ne $Version -or $package.UpgradeCode -ne '{FCED17E9-B1F0-4446-A032-E2D83F19DB6A}'){throw 'Unexpected package identity'}
$expected=@('vcruntime140.dll','WinBlood-Recover-Explorer.cmd','wb-login.exe','wb-bar.exe','wb-disk.exe','wb-files.exe','wb-setup.exe','zrq-find.exe','zrq-find-svc.exe','zrq-gov.exe','zrq-gov-tray.exe','zrq-ui.exe','updates.ini','automatic.ini','worktree-lease.ps1','worktree-maintenance.ps1')
$files=$xml.GetElementsByTagName('File')
if($files.Count -ne $expected.Count -or (Compare-Object $expected @($files | ForEach-Object {$_.Name}))){throw 'Unexpected MSI payload'}
if(!($package.Property | Where-Object {$_.Id -eq 'ARPPRODUCTICON' -and $_.Value -eq 'WinBlood.exe'}) -or
   $package.Icon.Id -ne 'WinBlood.exe'){throw 'Installed apps icon missing'}
if(!('WinBloodIconTest' -as [type])){
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class WinBloodIconTest {
    [DllImport("kernel32",CharSet=CharSet.Unicode)] static extern IntPtr LoadLibraryEx(string path,IntPtr file,uint flags);
    [DllImport("kernel32")] static extern bool FreeLibrary(IntPtr lib);
    [DllImport("user32",CharSet=CharSet.Unicode)] static extern IntPtr LoadImage(IntPtr lib,IntPtr name,uint type,int x,int y,uint flags);
    [DllImport("user32")] static extern bool DestroyIcon(IntPtr icon);
    public static void Check(string path,byte[] ico) {
        int[] sizes={16,20,24,32,40,48,64,128,256};
        var lib=LoadLibraryEx(path,IntPtr.Zero,2); // LOAD_LIBRARY_AS_DATAFILE
        if(lib==IntPtr.Zero) throw new Exception("Cannot open "+path);
        try {
            var exe=System.IO.File.ReadAllBytes(path);
            foreach(int n in sizes) {
                int offset=6+16*Array.IndexOf(sizes,n);
                var size=BitConverter.ToInt32(ico,offset+8);
                var frame=BitConverter.ToInt32(ico,offset+12);
                if(ico[offset]!=(n%256) || exe.AsSpan().IndexOf(ico.AsSpan(frame,size))<0)
                    throw new Exception("Wrong or missing "+n+"px icon in "+path);
                var icon=LoadImage(lib,(IntPtr)1,1,n,n,0);
                if(icon==IntPtr.Zero) throw new Exception("Cannot load "+n+"px icon in "+path);
                DestroyIcon(icon);
            }
        } finally { FreeLibrary(lib); }
    }
}
'@
}
$icons=@{Bar='bar'; Files='files'; Disk='disk'; TaskManager='task-manager'; Ui='search'}
foreach($file in $files){
    if($file.Name -like '*.exe') {
        $icon=$icons[$file.Id] ?? 'winblood'
        [WinBloodIconTest]::Check("$dir\File\$($file.Id)",[IO.File]::ReadAllBytes("$root\packaging\icons\$icon.ico"))
        $versionInfo=[Diagnostics.FileVersionInfo]::GetVersionInfo("$dir\File\$($file.Id)")
        if($versionInfo.FileVersion -ne "$Version.0" -or $versionInfo.OriginalFilename -ne $file.Name){throw "Invalid Windows metadata for $($file.Id)"}
    }
    if((Get-FileHash -LiteralPath "$dir\File\$($file.Id)").Hash -ne (Get-FileHash -LiteralPath "$Payload\$($file.Name)").Hash){
        throw "Embedded file mismatch for $($file.Name)"
    }
}
$service=$xml.GetElementsByTagName('ServiceInstall')[0]
$control=$xml.GetElementsByTagName('ServiceControl')[0]
if($service.Name -ne 'ZrqFindSvc' -or $service.Arguments -ne '--service --drives AUTO --user-sid [UserSID]' -or
    $control.Name -ne $service.Name -or $control.Remove -ne 'uninstall' -or $control.Stop -ne 'both' -or $control.Start -ne 'install'){
    throw 'Unexpected service lifecycle'
}
$shortcuts=$xml.GetElementsByTagName('Shortcut')
if($shortcuts.Count -ne 11 -or '--switcher' -notin $shortcuts.Arguments -or 'photo' -notin $shortcuts.Arguments -or '--desktop' -notin $shortcuts.Arguments -or '--return' -notin $shortcuts.Arguments -or '--check-updates' -notin $shortcuts.Arguments){throw 'Start menu entries missing'}
# Read the actual sequence numbers. WiX decompile may reconstruct a different schedule.
$installer=New-Object -ComObject WindowsInstaller.Installer
$db=$installer.OpenDatabase((Resolve-Path $Msi).Path,0)
$view=$db.OpenView('SELECT * FROM InstallExecuteSequence')
$view.Execute()
$seq=@{}
while($row=$view.Fetch()){$seq[$row.StringData(1)]=$row.IntegerData(3)}
$view.Close()
if(!($seq.FindRelatedProducts -lt $seq.LaunchConditions -and $seq.AppSearch -lt $seq.LaunchConditions -and
    $seq.InstallInitialize -lt $seq.RemoveExistingProducts -and $seq.RemoveExistingProducts -lt $seq.InstallFiles)){
    throw 'Unexpected MSI upgrade sequence'
}
$guard=($package.Launch | Where-Object {$_.Condition -match 'EXISTINGSEARCH'}).Condition
if($guard -ne 'Installed OR NOT EXISTINGSEARCH OR (WIX_UPGRADE_DETECTED AND OWNER = UserSID)'){throw 'Existing service guard missing'}
# Open an isolated MSI session and evaluate conditions without running installation.
$installer.UILevel=2
$session=$installer.OpenPackage((Resolve-Path $Msi).Path,1)
$session.Property('Installed')=''
$session.Property('EXISTINGSEARCH')=''
$session.Property('WIX_UPGRADE_DETECTED')=''
if($session.EvaluateCondition($guard) -ne 1){throw 'Fresh installation incorrectly blocked'}
$floor=($package.Launch | Where-Object {$_.Condition -match 'WINBUILDTEXT'}).Condition
foreach($case in @('9600','18363','19041','26100')){
    $session.Property('WINBUILDTEXT')=$case
    $want=[int]([int]$case -ge 19041)
    if($session.EvaluateCondition($floor) -ne $want){throw "Wrong launch condition on build $case"}
}
$session.Property('EXISTINGSEARCH')='existing'
if($session.EvaluateCondition($guard) -ne 0){throw 'Unmanaged service would be overwritten'}
$session.Property('WIX_UPGRADE_DETECTED')='previous'
$session.Property('OWNER')='another-user'
if($session.EvaluateCondition($guard) -ne 0){throw 'Cross-user service upgrade allowed'}
$session.Property('OWNER')=$session.Property('UserSID')
if($session.EvaluateCondition($guard) -ne 1){throw 'Same-user upgrade incorrectly blocked'}
Write-Host "Verified $($files.Count) embedded files, icons, shortcuts, service controls and upgrade sequence"
