#Requires -Version 7.2
# Only run in the disposable Windows build VM. Never use the developer machine.
param([Parameter(Mandatory)][string]$Version)
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or
   $env:GITHUB_REPOSITORY -cne 'HumanDotPy/WinBlood' -or $env:GITHUB_REF -ne 'refs/heads/main'){
    throw 'This test requires the WinBlood GitHub-hosted main branch runner.'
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
function Invoke-Installer([string]$Action) {
    $log=Join-Path $env:RUNNER_TEMP "winblood-$Action.log"
    $p=Start-Process msiexec.exe -ArgumentList "/$Action ""$msi"" /qn /norestart /L*v ""$log""" -WindowStyle Hidden -PassThru -Wait
    if($p.ExitCode -ne 0){
        Select-String $log -Pattern 'Return value 3|Error [0-9]{4}' -Context 2,0 | Select-Object -First 4
        throw "Windows Installer /$Action failed with code $($p.ExitCode)"
    }
    Write-Host "Windows Installer /$Action succeeded"
}
function Assert-Installed {
    $sid=[Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    $service=Get-CimInstance Win32_Service -Filter "Name='ZrqFindSvc'"
    if($service.State -ne 'Running' -or !$service.PathName.Contains("--user-sid $sid") -or
        (Get-ItemPropertyValue $key Owner) -ne $sid){throw 'Search service or owner mismatch'}
    if(@(Get-ChildItem $menu -Filter '*.lnk').Count -ne 11){throw 'Unexpected Start menu entries'}
    $settings=Get-Content "$folder\updates.ini"
    if("Version=$Version" -notin $settings -or 'Repository=HumanDotPy/WinBlood' -notin $settings -or
        'Nightly=1' -notin $settings -or !(Test-Path "$folder\automatic.ini")){throw 'Incorrect update settings'}
    foreach($exe in Get-ChildItem (Join-Path (Split-Path $msi) 'payload') -Filter '*.exe'){
        if((Get-FileHash $exe.FullName).Hash -ne (Get-FileHash (Join-Path $folder $exe.Name)).Hash){throw "Mismatch for $($exe.Name)"}
    }
}
Assert-Clean
Invoke-Installer i
try {
    Assert-Installed
    Invoke-Installer fvomus
    Assert-Installed
} finally { Invoke-Installer x }
Assert-Clean
Write-Host 'Service, registration, program files and Start menu removed'
