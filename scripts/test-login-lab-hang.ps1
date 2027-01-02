# Disposable WinBlood Login Lab only. Deliberately stall the guardian for one trial.
# Run from a separate guest control session after the shell has reached steady state.
$ProgressPreference='SilentlyContinue';$ErrorActionPreference='Stop'
if($env:COMPUTERNAME -ne 'WB-LoginLab' -or $env:USERNAME -ne 'LabUser'){throw 'wrong guest'}
$key=[Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software\Microsoft\Windows NT\CurrentVersion\Winlogon')
if(!$key -or $key.GetValueNames() -contains 'Shell'){throw 'Override was not consumed'}
if(!(Test-Path "$env:USERPROFILE\WinBlood-Recover-Explorer.cmd")){throw 'Missing recovery script'}
$guard=@(Get-CimInstance Win32_Process -Filter "Name = 'wb-bar.exe'"|Where-Object {$_.CommandLine -eq '"C:\Program Files\WinBlood\wb-bar.exe" --shell'})
if($guard.Count -ne 1 -or $guard[0].ExecutablePath -ne 'C:\Program Files\WinBlood\wb-bar.exe'){throw 'expected installed guardian'}
$p=Get-Process -Id $guard[0].ProcessId
if($p.Path -ne $guard[0].ExecutablePath -or (Get-Process explorer -ErrorAction SilentlyContinue)){throw 'unexpected desktop'}
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public class LabPause {
 [DllImport("kernel32.dll")] public static extern bool GetExitCodeProcess(IntPtr handle,out uint code);
 [DllImport("kernel32.dll")] public static extern IntPtr OpenThread(uint access,bool inherit,uint id);
 [DllImport("kernel32.dll")] public static extern uint GetProcessIdOfThread(IntPtr t);
 [DllImport("kernel32.dll")] public static extern uint SuspendThread(IntPtr t);
 [DllImport("kernel32.dll")] public static extern uint ResumeThread(IntPtr t);
 [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr t);
}
"@
$processHandle=$p.Handle
$handles=@()
try {
 foreach($t in $p.Threads){
  $h=[LabPause]::OpenThread(0x802,$false,$t.Id)
  if($h -eq [IntPtr]::Zero){continue}
  if([LabPause]::GetProcessIdOfThread($h) -ne $p.Id -or [LabPause]::SuspendThread($h) -eq [uint32]::MaxValue){[void][LabPause]::CloseHandle($h);continue}
  $handles+=$h
 }
 if(!$handles.Count){throw 'no guardian threads'}
 $timer=[Diagnostics.Stopwatch]::StartNew()
 if(!$p.WaitForExit(25000)){throw 'watchdog did not recover'}
 [uint32]$code=0
 if(![LabPause]::GetExitCodeProcess($processHandle,[ref]$code)){throw 'Could not read guardian exit'}
 "Guardian $($p.Id) exited after $($timer.ElapsedMilliseconds)ms. Exit code $($code.ToString('X8'))"
 if($code.ToString('X8') -ne 'DEAD0002'){throw 'unexpected exit'}
} finally {
 foreach($h in $handles){[void][LabPause]::ResumeThread($h);[void][LabPause]::CloseHandle($h)}
}
$deadline=[datetime]::UtcNow.AddSeconds(40)
do {
    Start-Sleep -Milliseconds 500
    $explorer=Get-Process explorer -ErrorAction SilentlyContinue | Where-Object SessionId -eq $guard[0].SessionId
} until($explorer -or [datetime]::UtcNow -gt $deadline)
if(!$explorer -or $key.GetValueNames() -contains 'Shell'){throw 'Recovery failed'}
"Explorer PID $($explorer.Id) in session $($guard[0].SessionId), Shell override absent"
$key.Dispose()
