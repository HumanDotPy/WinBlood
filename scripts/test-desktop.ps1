#Requires -Version 7.2
param([Parameter(Mandatory)][string]$Payload,[switch]$Capture)
$ErrorActionPreference='Stop'
$bar=(Resolve-Path (Join-Path $Payload 'wb-bar.exe')).Path
$work=Join-Path (Split-Path $PSScriptRoot) '.blood'
New-Item -ItemType Directory -Force $work | Out-Null
$driver=Join-Path $work 'test-desktop.exe'
$registry='HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon'
function Read-ShellValue {
    (Get-ItemProperty -LiteralPath $registry -ErrorAction SilentlyContinue).Shell
}
function Get-DesktopOwners {
    @((Get-Process explorer -ErrorAction Ignore | Where-Object SessionId -eq ([Diagnostics.Process]::GetCurrentProcess().SessionId)).Id | Sort-Object) -join ','
}
# The drivers, redirected logs and emergency hotkey are shared by tests in this session.
$gate=[Threading.Mutex]::new($false,'Local\WinBloodDesktopTests')
$locked=$false
try {
    try { $locked=$gate.WaitOne([TimeSpan]::FromMinutes(3)) }
    catch [Threading.AbandonedMutexException] { $locked=$true }
    if(!$locked){throw 'Timed out waiting for another desktop test to finish'}
    $original=Read-ShellValue
    $owners=Get-DesktopOwners
    & "$PSScriptRoot/one-login.ps1" -Action Test -Payload $Payload
    clang "$PSScriptRoot/test-desktop-apps.c" -o "$work/test-desktop-apps.exe"
    if($LASTEXITCODE){throw 'AppsFolder driver compilation failed'}
    & "$work/test-desktop-apps.exe"
    if($LASTEXITCODE){throw "Packaged app discovery failed ($LASTEXITCODE)"}
    clang "$PSScriptRoot/test-desktop-launch.c" -o "$work/test-desktop-launch.exe"
    if($LASTEXITCODE){throw 'Shortcut driver compilation failed'}
    & "$work/test-desktop-launch.exe"
    if($LASTEXITCODE){throw "Desktop shortcut test failed ($LASTEXITCODE)"}
    clang "$PSScriptRoot/test-primary.c" -o "$work/test-primary.exe" -Xlinker user32.lib
    if($LASTEXITCODE){throw 'Primary driver compilation failed'}
    & "$work/test-primary.exe" $bar
    if($LASTEXITCODE){throw "Primary shell handoff failed ($LASTEXITCODE)"}
    clang "$PSScriptRoot/test-session-clipboard.c" -o "$work/test-session-clipboard.exe" -Xlinker user32.lib
    if($LASTEXITCODE){throw 'Clipboard driver compilation failed'}
    & "$work/test-session-clipboard.exe"
    if($LASTEXITCODE){throw "Private clipboard test failed ($LASTEXITCODE)"}
    clang "$PSScriptRoot/test-desktop.c" -o $driver -Xlinker user32.lib -Xlinker gdi32.lib
    if($LASTEXITCODE){throw 'Desktop driver compilation failed'}
    foreach($mode in '--desktop-test','--recovery-test','--hang-test'){
        $trial=Start-Process $bar -ArgumentList $mode -WindowStyle Hidden -PassThru -Wait -RedirectStandardOutput "$work/session.out" -RedirectStandardError "$work/session.err"
        if($trial.ExitCode){
            Get-Content "$work/session.err"
            throw "$mode failed ($($trial.ExitCode))"
        }
        $result=Get-Content "$work/session.out" -Raw | ConvertFrom-Json
        $expected=if($mode -eq '--recovery-test'){4}else{1}
        if($result.result -ne 0 -or $result.attempts_after_failure -ne $expected){throw "Unexpected recovery state $result"}
        Write-Host "$mode passed after $expected simulated host failure(s)"
    }
    Push-Location $work
    try {
        if($Capture){& $driver $bar capture}else{& $driver $bar}
        if($LASTEXITCODE){throw "Isolated application test failed ($LASTEXITCODE)"}
    } finally {
        Pop-Location
        if($original -ne (Read-ShellValue) -or $owners -ne (Get-DesktopOwners)){throw 'Original shell changed during the trial'}
    }
    Write-Host 'Original Explorer processes and per-user Winlogon shell unchanged'
} finally {
    if($locked){$gate.ReleaseMutex()}
    $gate.Dispose()
}
