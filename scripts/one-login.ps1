#Requires -Version 7.2
# Experimental, for a disposable Windows profile. No machine-wide changes.
[CmdletBinding()]
param(
    [ValidateSet('Check','Stage','Undo','Test')][string]$Action='Check',
    [string]$Payload=''
)
$ErrorActionPreference='Stop'
$repoRoot=Split-Path -Parent $PSScriptRoot
$recoverTemplate=Join-Path $repoRoot 'packaging\WinBlood-Recover-Explorer.cmd'
$profileRecover=Join-Path $env:USERPROFILE 'WinBlood-Recover-Explorer.cmd'
$path='Software\Microsoft\Windows NT\CurrentVersion\Winlogon'

function Test-WinBloodShellValue([string]$Value,[string]$ExpectedBin='') {
    if([string]::IsNullOrEmpty($Value)){return $false}
    if($ExpectedBin){
        $c1='"'+$ExpectedBin+'\wb-login.exe" --sign-in-once'
        $c2='"'+$ExpectedBin+'\wb-bar.exe" --sign-in-once'
        return ($Value -ceq $c1) -or ($Value -ceq $c2)
    }
    return $Value -cmatch '^"[A-Za-z]:\\[^"]+\\(wb-login|wb-bar)\.exe" --sign-in-once$'
}

if($Action -ne 'Undo' -and [string]::IsNullOrWhiteSpace($Payload)){
    throw "Parameter -Payload is required for Action=$Action"
}
$bin=''
if(-not [string]::IsNullOrWhiteSpace($Payload)){
    $bin=if($Action -eq 'Undo'){
        $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Payload).TrimEnd('\')
    }else{(Resolve-Path -LiteralPath $Payload).Path.TrimEnd('\')}
}
$exe=if($bin){Join-Path $bin 'wb-login.exe'}else{''}
$command=if($exe){'"'+$exe+'" --sign-in-once'}else{''}

function Set-OneLogin([Microsoft.Win32.RegistryKey]$Key) {
    if($Key.GetValueNames() -contains 'Shell'){throw 'An existing user shell override must be preserved'}
    $Key.SetValue('Shell',$command,[Microsoft.Win32.RegistryValueKind]::String)
    $Key.Flush()
    if($Key.GetValue('Shell') -cne $command){throw 'Failed to verify shell registration'}
}
function Undo-OneLogin([Microsoft.Win32.RegistryKey]$Key,[string]$ExpectedBin='') {
    if($Key.GetValueNames() -notcontains 'Shell'){return}
    $val=$Key.GetValue('Shell')
    if($Key.GetValueKind('Shell') -ne 'String' -or -not (Test-WinBloodShellValue $val $ExpectedBin)){
        throw 'Refusing to remove another shell'
    }
    $Key.DeleteValue('Shell')
    $Key.Flush()
    if($Key.GetValueNames() -contains 'Shell'){throw 'Shell override is still present'}
}

if($Action -eq 'Test'){
    $mock="Software\WinBlood\LoginTest-$([guid]::NewGuid())"
    $key=[Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($mock)
    try {
        # 1. Exact-path stage & undo + payload-less affected-profile undo
        Set-OneLogin $key
        Undo-OneLogin $key $bin
        Undo-OneLogin $key $bin
        Set-OneLogin $key
        Undo-OneLogin $key ''
        # 2. Foreign shell protection
        $key.SetValue('Shell','existing.exe')
        $refused=0
        try { Set-OneLogin $key } catch { $refused++ }
        try { Undo-OneLogin $key $bin } catch { $refused++ }
        try { Undo-OneLogin $key '' } catch { $refused++ }
        if($refused -ne 3 -or $key.GetValue('Shell') -ne 'existing.exe'){throw 'Existing shell was not protected'}
        $key.DeleteValue('Shell')
        # 3. Independent cmd.exe recovery script (works even if wb-login.exe never starts)
        if(!(Test-Path -LiteralPath $recoverTemplate -PathType Leaf)){throw "Missing $recoverTemplate"}
        $prevReg=$env:WINBLOOD_RECOVER_REGKEY
        $prevNoExp=$env:WINBLOOD_RECOVER_NO_EXPLORER
        try {
            $env:WINBLOOD_RECOVER_REGKEY="HKCU\$mock"
            $env:WINBLOOD_RECOVER_NO_EXPLORER='1'
            Set-OneLogin $key
            & cmd.exe /d /c "`"$recoverTemplate`"" | Out-Null
            if($LASTEXITCODE -ne 0 -or ($key.GetValueNames() -contains 'Shell')){throw 'Independent cmd recovery failed to remove WinBlood shell'}
            $key.SetValue('Shell','existing.exe')
            & cmd.exe /d /c "`"$recoverTemplate`"" | Out-Null
            if($LASTEXITCODE -ne 2 -or $key.GetValue('Shell') -ne 'existing.exe'){throw 'Independent cmd recovery did not protect foreign shell'}
            $key.DeleteValue('Shell')
        } finally {
            $env:WINBLOOD_RECOVER_REGKEY=$prevReg
            $env:WINBLOOD_RECOVER_NO_EXPLORER=$prevNoExp
        }
        # 4. Native wb-login.exe automatic rollback + hung-bar startup timeout recovery
        Set-OneLogin $key
        $work=Join-Path $repoRoot '.blood'
        New-Item -ItemType Directory -Force $work | Out-Null
        $driver=Join-Path $work 'test-login.exe'
        clang "$PSScriptRoot/test-login.c" -o $driver -Xlinker advapi32.lib -Xlinker user32.lib
        if($LASTEXITCODE){throw 'Could not build login test'}
        & $driver $mock $exe
        if($LASTEXITCODE -or $key.GetValueNames() -contains 'Shell'){throw 'Automatic rollback or hung-bar recovery failed'}
        Write-Host 'Isolated user key passed stage, exact+profile-wide undo, independent cmd recovery, hung-bar timeout, and foreign shell protection'
    } finally {
        $key.Dispose()
        [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKey($mock)
    }
    return
}
if($Action -eq 'Undo'){
    $key=[Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($path,$true)
    if($key){try { Undo-OneLogin $key $bin } finally { $key.Dispose() }}
    if((Test-Path -LiteralPath $profileRecover) -and (Test-Path -LiteralPath $recoverTemplate)){
        if((Get-FileHash -LiteralPath $profileRecover).Hash -eq (Get-FileHash -LiteralPath $recoverTemplate).Hash){
            Remove-Item -LiteralPath $profileRecover -Force -ErrorAction SilentlyContinue
        }
    }
    return
}
if($exe -notmatch '^[a-zA-Z]:\\' -or $command.Length -ge 260 -or $exe.Contains(',')){throw 'Use a short, local installation path without commas'}
foreach($name in 'wb-login','wb-bar','wb-setup','wb-files','wb-disk','zrq-ui','zrq-gov-tray'){
    if(!(Test-Path -LiteralPath "$bin\$name.exe" -PathType Leaf)){throw "Missing $name.exe"}
}
if(!(Test-Path -LiteralPath "$bin\vcruntime140.dll" -PathType Leaf) -and
   !(Test-Path -LiteralPath "$env:WINDIR\System32\vcruntime140.dll" -PathType Leaf)){
    throw 'Missing Visual C++ runtime. Use the complete WinBlood MSI payload.'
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
    # The payload can be read-only (e.g. Program Files). Keep rescue independent.
    $digest=(Get-FileHash -LiteralPath $recoverTemplate -ErrorAction Stop).Hash
    if(!(Test-Path -LiteralPath $profileRecover)){
        [IO.File]::Copy($recoverTemplate,$profileRecover,$false)
    }
    if((Get-FileHash -LiteralPath $profileRecover -ErrorAction Stop).Hash -ne $digest){
        throw "Existing recovery file differs. Preserve it before staging: $profileRecover"
    }
    $key=[Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($path)
    try { Set-OneLogin $key } finally { $key.Dispose() }
    Write-Host "Staged for one login. Independent recovery script written to $profileRecover."
}
