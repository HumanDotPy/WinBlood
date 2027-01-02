# WinBlood Worktree Maintenance — Deterministic Blood-Native Recurring Workflow
#
# Defaults to strictly --dry-run until the owner explicitly authorizes policy & scope.
# Zero LLM tokens for routine housekeeping; optional -RunDeepSeekTriage summarizes
# ambiguous/protected cases read-only as a last-resort digest.
[CmdletBinding()]
param(
    [string]$WbDisk = $(if (Test-Path -LiteralPath "$PSScriptRoot\wb-disk.exe" -PathType Leaf) {
        "$PSScriptRoot\wb-disk.exe"
    } else {
        "$env:LOCALAPPDATA\Programs\ZeroRequiem\bin\wb-disk.exe"
    }),
    [string]$Drive = 'F',
    [string]$PolicyFile = "$env:LOCALAPPDATA\WinBlood\worktree-policy.json",
    [string]$LeaseFile = "$env:LOCALAPPDATA\WinBlood\worktree-leases.json",
    [string]$ReportDir = "$env:LOCALAPPDATA\WinBlood\worktree-reports",
    [switch]$Apply,
    [switch]$IncludeCaches,
    [switch]$InstallSchedule,
    [switch]$RemoveSchedule,
    [switch]$RunDeepSeekTriage,
    [string]$TaskName = 'WinBlood - Worktree Maintenance'
)
$ErrorActionPreference = 'Stop'

if ($RemoveSchedule) {
    Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false -ErrorAction SilentlyContinue
    Write-Output "Removed scheduled task '$TaskName'."
    return
}

if ($InstallSchedule) {
    $scriptPath = (Resolve-Path $PSCommandPath).Path
    # Scheduled task ALWAYS installs in dry-run mode unless -Apply is explicitly requested by owner
    $argList = "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$scriptPath`" -Drive `"$Drive`" -PolicyFile `"$PolicyFile`" -LeaseFile `"$LeaseFile`" -ReportDir `"$ReportDir`""
    if ($Apply) { $argList += ' -Apply' }
    if ($IncludeCaches) { $argList += ' -IncludeCaches' }
    $action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument $argList
    $tDaily = New-ScheduledTaskTrigger -Daily -At '03:30'
    $tIdle = New-ScheduledTaskTrigger -AtLogOn -User $env:USERNAME
    $principal = New-ScheduledTaskPrincipal -UserId $env:USERNAME -LogonType Interactive -RunLevel Limited
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -StartWhenAvailable -ExecutionTimeLimit (New-TimeSpan -Minutes 15)
    Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger @($tDaily, $tIdle) -Principal $principal -Settings $settings -Description 'Deterministic Blood-native WinBlood Worktree Manager maintenance (dry-run until owner-approved).' -Force | Out-Null
    Write-Output "Registered per-user task '$TaskName' (mode=$(if ($Apply) { 'policy-gated-apply' } else { 'dry-run' }))."
    return
}

if (!(Test-Path -LiteralPath $WbDisk)) { throw "wb-disk.exe not found at $WbDisk" }
New-Item -ItemType Directory -Force -Path $ReportDir | Out-Null
$latestReport = Join-Path $ReportDir 'latest-maintain.json'

$args = @('worktree-maintain', '--drive', $Drive, '--policy-file', $PolicyFile, '--lease-file', $LeaseFile, '--report-out', $latestReport)
if ($Apply) { $args += '--apply' } else { $args += '--dry-run' }
if ($IncludeCaches) { $args += '--include-caches' }

$raw = & $WbDisk @args
$exitCode = $LASTEXITCODE
if ($exitCode -and $exitCode -ne 0) {
    Write-Warning "wb-disk worktree-maintain exited with code $exitCode"
}
$rep = $raw | ConvertFrom-Json

# Optional last-resort DeepSeek read-only triage digest for ambiguous worktrees ONLY
if ($RunDeepSeekTriage -and $rep.ambiguous_triage.Count -gt 0) {
    $dsh = Get-Command dsh -ErrorAction SilentlyContinue
    if ($dsh) {
        $triageJson = Join-Path $ReportDir 'ambiguous-triage.json'
        $triageMd = Join-Path $ReportDir 'ambiguous-triage.md'
        $rep.ambiguous_triage | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $triageJson -Encoding utf8
        $prompt = "Read $triageJson (read-only; do NOT modify any files or run git commands). Produce a concise markdown checklist grouped by repository recommending Keep vs Archive vs Review for each ambiguous worktree, noting dirty edits, unreferenced detached HEADs, and valuable ignored artifacts."
        & $dsh.Source headless -p $prompt | Set-Content -LiteralPath $triageMd -Encoding utf8
    }
}

$raw
