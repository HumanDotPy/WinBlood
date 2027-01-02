# WinBlood Worktree Agent Lease Helper
# Agents call this when creating/working in/finishing a linked worktree so active
# checkouts stay protected and released clean checkouts can be reclaimed automatically.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('register', 'heartbeat', 'release', 'prune', 'list')][string]$Action,
    [string]$Path = (Get-Location).Path,
    [string]$Agent = $env:WINBLOOD_AGENT_ID,
    [string]$Owner = $env:USERNAME,
    [string]$Purpose = '',
    [int]$TtlHours = 4,
    [int]$PidValue = $PID,
    [string]$LeaseFile = "$env:LOCALAPPDATA\WinBlood\worktree-leases.json",
    [string]$WbDisk = $(if (Test-Path -LiteralPath "$PSScriptRoot\wb-disk.exe" -PathType Leaf) {
        "$PSScriptRoot\wb-disk.exe"
    } else {
        "$env:LOCALAPPDATA\Programs\ZeroRequiem\bin\wb-disk.exe"
    })
)
$ErrorActionPreference = 'Stop'
if (!(Test-Path -LiteralPath $WbDisk)) { throw "wb-disk.exe not found at $WbDisk" }
if ([string]::IsNullOrWhiteSpace($Agent)) { $Agent = "agent-$env:USERNAME" }

switch ($Action) {
    'register'  { & $WbDisk worktree-lease-register $Path --agent $Agent --owner $Owner --purpose $Purpose --ttl-hours $TtlHours --pid $PidValue --lease-file $LeaseFile }
    'heartbeat' { & $WbDisk worktree-lease-heartbeat $Path --agent $Agent --ttl-hours $TtlHours --lease-file $LeaseFile }
    'release'   { & $WbDisk worktree-lease-release $Path --agent $Agent --lease-file $LeaseFile }
    'prune'     { & $WbDisk worktree-lease-prune --lease-file $LeaseFile }
    'list'      { & $WbDisk worktree-lease-list --lease-file $LeaseFile }
}
exit $LASTEXITCODE
