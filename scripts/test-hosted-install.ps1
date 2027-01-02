#Requires -Version 7.2
# Only run in the disposable Windows build VM. Never use the developer machine.
param([Parameter(Mandatory)][string]$Version)
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or
   $env:GITHUB_REPOSITORY -cne 'HumanDotPy/WinBlood'){
    throw 'This test requires a WinBlood GitHub-hosted runner.'
}
$folder=Join-Path $env:ProgramFiles 'WinBlood'
$menu=Join-Path ([Environment]::GetFolderPath('CommonPrograms')) 'WinBlood'
$key='HKLM:\Software\HumanDotPy\WinBlood'
$msi=(Resolve-Path "artifacts/WinBlood-$Version-Nightly-prerelease/WinBlood-$Version-Nightly-x64-UNSIGNED.msi").Path
function Assert-Clean {
    if((Get-Service ZrqFindSvc -ErrorAction SilentlyContinue) -or (Test-Path $folder) -or (Test-Path $menu) -or (Test-Path $key)){
        throw 'WinBlood service, app directory, shortcuts or registration already present'
    }
}
function Invoke-Installer([string]$Action,[string]$Package=$msi,[switch]$Rollback,[switch]$Downgrade) {
    $tag = if($Rollback){"$Action-rollback"}elseif($Downgrade){"$Action-downgrade"}else{"$Action-$(Split-Path $Package -LeafBase)"}
    $log=Join-Path $env:RUNNER_TEMP "winblood-$tag.log"
    $p=Start-Process msiexec.exe -ArgumentList "/$Action ""$Package"" /qn /norestart /L*v ""$log""" -WindowStyle Hidden -PassThru -Wait
    if($Rollback){
        if($p.ExitCode -ne 1603 -or !(Select-String -Quiet -Path $log -SimpleMatch 'WinBlood rollback fixture')){throw 'Injected upgrade failure did not execute'}
        Write-Host 'Windows Installer rollback fixture verified (exit 1603)'
        return
    }
    if($Downgrade){
        if($p.ExitCode -ne 1603 -or !(Select-String -Quiet -Path $log -SimpleMatch 'WIX_DOWNGRADE_DETECTED')){throw "Downgrade was not blocked (exit $($p.ExitCode))"}
        Write-Host 'Windows Installer downgrade block verified (exit 1603, WIX_DOWNGRADE_DETECTED)'
        return
    }
    if($p.ExitCode -ne 0){
        Select-String $log -Pattern 'Return value 3|Error [0-9]{4}' -Context 2,0 | Select-Object -First 4
        throw "Windows Installer /$Action failed with code $($p.ExitCode)"
    }
    Write-Host "Windows Installer /$Action succeeded"
}
function Assert-Installed([string]$Expected=$Version,[string]$Package=$msi) {
    $sid=[Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    $service=Get-CimInstance Win32_Service -Filter "Name='ZrqFindSvc'"
    if($service.State -ne 'Running' -or !$service.PathName.Contains("--user-sid $sid") -or
        (Get-ItemPropertyValue $key Owner) -ne $sid){throw 'Search service or owner mismatch'}
    if(@(Get-ChildItem $menu -Filter '*.lnk').Count -ne 11){throw 'Unexpected Start menu entries'}
    $settings=Get-Content "$folder\updates.ini"
    if("Version=$Expected" -notin $settings -or 'Repository=HumanDotPy/WinBlood' -notin $settings -or
        'Nightly=1' -notin $settings -or !(Test-Path "$folder\automatic.ini")){throw 'Incorrect update settings'}
    foreach($exe in Get-ChildItem (Join-Path (Split-Path $Package) 'payload') -File | Where-Object Extension -in '.exe','.dll','.cmd','.ps1'){
        if((Get-FileHash $exe.FullName).Hash -ne (Get-FileHash (Join-Path $folder $exe.Name)).Hash){throw "Mismatch for $($exe.Name)"}
    }
}
Assert-Clean
$previous="0.3.$(([version]$Version).Build-1)"
$old=(Resolve-Path "artifacts/WinBlood-$previous-Nightly-prerelease/WinBlood-$previous-Nightly-x64-UNSIGNED.msi").Path
# Only mutate a disposable copy. Type 19 fails between file replacement and commit.
$broken=Join-Path $env:RUNNER_TEMP 'rollback-test.msi'
Copy-Item -LiteralPath $msi -Destination $broken
$installer=New-Object -ComObject WindowsInstaller.Installer
$db=$installer.OpenDatabase($broken,1)
foreach($sql in @(
    "INSERT INTO ``CustomAction`` (``Action``,``Type``,``Target``) VALUES ('RollbackFixture',19,'WinBlood rollback fixture')",
    "INSERT INTO ``InstallExecuteSequence`` (``Action``,``Sequence``) VALUES ('RollbackFixture',5990)"
)){
    $view=$db.OpenView($sql)
    $view.Execute()
    $view.Close()
}
$db.Commit()
$view=$db=$installer=$null
[GC]::Collect()
[GC]::WaitForPendingFinalizers()
Invoke-Installer i $old
$installed=$old
try {
    Assert-Installed $previous $old
    Invoke-Installer i $broken -Rollback
    Assert-Installed $previous $old
    Invoke-Installer i
    $installed=$msi
    Assert-Installed
    Invoke-Installer i $old -Downgrade
    Assert-Installed
    # Execute installed entry points directly from Program Files.
    & "$PSScriptRoot/test-files-next.ps1" -Exe (Join-Path $folder 'wb-files.exe')
    & "$PSScriptRoot/test-space-management.ps1" -DiskExe (Join-Path $folder 'wb-disk.exe') -CleanupOnly
    # Execute the same private-desktop launch path, including the tray Search command, from Program Files.
    & "$PSScriptRoot/test-desktop.ps1" -Payload $folder
    Invoke-Installer fvomus
    Assert-Installed
} finally { Invoke-Installer x $installed }
Assert-Clean
Write-Host 'Service, registration, program files and Start menu removed'
