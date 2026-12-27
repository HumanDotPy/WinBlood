#Requires -Version 7.2
param([Parameter(Mandatory)][string]$Payload,[switch]$Capture)
$ErrorActionPreference='Stop'
$bar=(Resolve-Path (Join-Path $Payload 'wb-bar.exe')).Path
$work=Join-Path (Split-Path $PSScriptRoot) '.blood'
$driver=Join-Path $work 'test-desktop.exe'
$registry='HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Winlogon'
function Read-ShellValue {
    (Get-ItemProperty -LiteralPath $registry -ErrorAction SilentlyContinue).Shell
}
function Get-DesktopOwners {
    @((Get-Process explorer -ErrorAction Ignore | Where-Object SessionId -eq ([Diagnostics.Process]::GetCurrentProcess().SessionId)).Id | Sort-Object) -join ','
}
$original=Read-ShellValue
$owners=Get-DesktopOwners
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
