#Requires -Version 7.2
# Experimental, for a disposable Windows profile. No machine-wide changes.
[CmdletBinding()]
param(
    [ValidateSet('Check','Stage','Undo','Test')][string]$Action='Check',
    [Parameter(Mandatory)][string]$Payload
)
$ErrorActionPreference='Stop'
$bin=if($Action -eq 'Undo'){
    $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Payload)
}else{(Resolve-Path -LiteralPath $Payload).Path}
$exe=Join-Path $bin 'wb-login.exe'
$command='"'+$exe+'" --sign-in-once'
$path='Software\Microsoft\Windows NT\CurrentVersion\Winlogon'
function Set-OneLogin([Microsoft.Win32.RegistryKey]$Key) {
    if($Key.GetValueNames() -contains 'Shell'){throw 'An existing user shell override must be preserved'}
    $Key.SetValue('Shell',$command,[Microsoft.Win32.RegistryValueKind]::String)
    $Key.Flush()
    if($Key.GetValue('Shell') -cne $command){throw 'Failed to verify shell registration'}
}
function Undo-OneLogin([Microsoft.Win32.RegistryKey]$Key) {
    if($Key.GetValueNames() -notcontains 'Shell'){return}
    $legacy='"'+(Join-Path $bin 'wb-bar.exe')+'" --sign-in-once'
    if($Key.GetValueKind('Shell') -ne 'String' -or $Key.GetValue('Shell') -cnotin @($command,$legacy)){throw 'Refusing to remove another shell'}
    $Key.DeleteValue('Shell')
    $Key.Flush()
    if($Key.GetValueNames() -contains 'Shell'){throw 'Shell override is still present'}
}
if($Action -eq 'Test'){
    $mock="Software\WinBlood\LoginTest-$([guid]::NewGuid())"
    $key=[Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($mock)
    try {
        Set-OneLogin $key
        Undo-OneLogin $key
        Undo-OneLogin $key
        $key.SetValue('Shell','existing.exe')
        $refused=0
        try { Set-OneLogin $key } catch { $refused++ }
        try { Undo-OneLogin $key } catch { $refused++ }
        if($refused -ne 2 -or $key.GetValue('Shell') -ne 'existing.exe'){throw 'Existing shell was not protected'}
        $key.DeleteValue('Shell')
        Set-OneLogin $key
        $driver=Join-Path (Split-Path $PSScriptRoot) '.blood/test-login.exe'
        clang "$PSScriptRoot/test-login.c" -o $driver -Xlinker advapi32.lib
        if($LASTEXITCODE){throw 'Could not build login test'}
        & $driver $mock $exe
        if($LASTEXITCODE -or $key.GetValueNames() -contains 'Shell'){throw 'Automatic rollback failed'}
        Write-Host 'Isolated user key passed stage, manual and automatic undo before forced startup failure, and foreign shell protection'
    } finally {
        $key.Dispose()
        [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKey($mock)
    }
    return
}
if($Action -eq 'Undo'){
    $key=[Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($path,$true)
    if($key){try { Undo-OneLogin $key } finally { $key.Dispose() }}
    return
}
if($exe -notmatch '^[a-zA-Z]:\\' -or $command.Length -ge 260 -or $exe.Contains(',')){throw 'Use a short, local installation path without commas'}
foreach($name in 'wb-login','wb-bar','wb-setup','wb-files','wb-disk','zrq-ui','zrq-gov-tray'){
    if(!(Test-Path -LiteralPath "$bin\$name.exe" -PathType Leaf)){throw "Missing $name.exe"}
}
if(!(Test-Path "$env:WINDIR\explorer.exe") -or (Get-ItemProperty "HKLM:\$path").Shell -ne 'explorer.exe'){throw 'Expected Explorer as the machine fallback'}
foreach($location in "HKCU:\$path",'HKCU:\Software\Microsoft\Windows\CurrentVersion\Policies\System','HKLM:\Software\Microsoft\Windows\CurrentVersion\Policies\System'){
    if((Test-Path $location) -and ((Get-Item $location).GetValueNames() -contains 'Shell')){throw "Existing override at $location"}
}
if(!(Test-Path "$env:WINDIR\System32\Taskmgr.exe" -PathType Leaf)){throw 'Windows Task Manager is missing'}
foreach($hive in 'HKCU:','HKLM:'){
    $policy="$hive\Software\Microsoft\Windows\CurrentVersion\Policies\System"
    if((Test-Path $policy) -and (Get-Item $policy).GetValue('DisableTaskMgr',0)){throw 'Task Manager disabled by policy'}
}
Write-Host "Explorer fallback and Windows Task Manager present. Candidate $command"
if($Action -eq 'Stage'){
    & "$PSScriptRoot/test-desktop.ps1" -Payload $bin
    $key=[Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($path)
    try { Set-OneLogin $key } finally { $key.Dispose() }
    Write-Host 'Staged for one login. Keep the payload in place until the override has been removed.'
}
