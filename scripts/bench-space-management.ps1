# WinBlood Space Management & Installed Apps — Serialized Benchmark & Accuracy Suite
# Serializes heavy benchmarks via %TEMP%\winblood-heavy-bench.lock and records live host contention.
# Read-only on real system data; NEVER deletes user files, NEVER runs Win32_Product / MSI repair, NEVER uninstalls apps.
param(
    [Parameter(Mandatory)][string]$DiskExe,
    [Parameter(Mandatory)][string]$SetupExe,
    [string]$OutJson = 'C:\Users\WillR\AppData\Local\Temp\wb-space-checkpoint\space-management-benchmark.json'
)
$ErrorActionPreference = 'Stop'

$lockPath = Join-Path ([IO.Path]::GetTempPath()) 'winblood-heavy-bench.lock'
$lockStream = $null
$lockWaitedMs = 0
$lockSw = [Diagnostics.Stopwatch]::StartNew()
while ($null -eq $lockStream -and $lockSw.ElapsedMilliseconds -lt 30000) {
    try {
        $lockStream = [IO.File]::Open($lockPath, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    } catch {
        Start-Sleep -Milliseconds 250
    }
}
$lockWaitedMs = $lockSw.ElapsedMilliseconds
$lockAcquired = ($null -ne $lockStream)

function Get-HostContention() {
    $cpu = 0.0
    $disk = 0.0
    try {
        $c = Get-Counter '\Processor(_Total)\% Processor Time','\PhysicalDisk(_Total)\% Disk Time' -ErrorAction SilentlyContinue
        if ($c) {
            $cpu = [Math]::Round($c.CounterSamples[0].CookedValue, 2)
            $disk = [Math]::Round($c.CounterSamples[1].CookedValue, 2)
        }
    } catch {}
    $gov = $null
    try {
        $raw = & zrq-gov --json 2>$null
        if ($raw) { $gov = $raw | ConvertFrom-Json }
    } catch {}
    $heavy = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -match 'blood|clang|lld|rustc|cargo|msbuild|cl' } | Select-Object -ExpandProperty ProcessName)
    return [ordered]@{
        timestamp_utc = (Get-Date).ToUniversalTime().ToString('o')
        cpu_pct = $cpu
        disk_pct = $disk
        ram_avail_mb = if ($gov) { $gov.snapshot.ram_avail_mb } else { $null }
        proc_count = if ($gov) { $gov.snapshot.proc_count } else { (Get-Process).Count }
        concurrent_build_procs = $heavy
    }
}

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class WbProcMem {
    [StructLayout(LayoutKind.Sequential)]
    public struct PROCESS_MEMORY_COUNTERS_EX {
        public uint cb;
        public uint PageFaultCount;
        public UIntPtr PeakWorkingSetSize;
        public UIntPtr WorkingSetSize;
        public UIntPtr QuotaPeakPagedPoolUsage;
        public UIntPtr QuotaPagedPoolUsage;
        public UIntPtr QuotaPeakNonPagedPoolUsage;
        public UIntPtr QuotaNonPagedPoolUsage;
        public UIntPtr PagefileUsage;
        public UIntPtr PeakPagefileUsage;
        public UIntPtr PrivateUsage;
    }
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool K32GetProcessMemoryInfo(IntPtr hProcess, out PROCESS_MEMORY_COUNTERS_EX pmc, uint cb);
}
"@ -ErrorAction SilentlyContinue

function Measure-Exe([string]$Exe, [string[]]$ArgList) {
    $argStr = ($ArgList | ForEach-Object {
        if ($_ -match '\s') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ }
    }) -join ' '
    $psi = [Diagnostics.ProcessStartInfo]::new($Exe, $argStr)
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $psi.StandardOutputEncoding = [Text.Encoding]::UTF8

    $sw = [Diagnostics.Stopwatch]::StartNew()
    $p = [Diagnostics.Process]::Start($psi)
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    $p.WaitForExit()
    $sw.Stop()

    $pmc = New-Object WbProcMem+PROCESS_MEMORY_COUNTERS_EX
    $pmc.cb = [uint32][Runtime.InteropServices.Marshal]::SizeOf($pmc)
    $peakWs = 0L
    $peakPm = 0L
    if ([WbProcMem]::K32GetProcessMemoryInfo($p.Handle, [ref]$pmc, $pmc.cb)) {
        $peakWs = [int64]$pmc.PeakWorkingSetSize.ToUInt64()
        $peakPm = [int64]$pmc.PeakPagefileUsage.ToUInt64()
    }
    $code = $p.ExitCode
    $txt = $outTask.GetAwaiter().GetResult().Trim()
    $null = $errTask.GetAwaiter().GetResult()
    $p.Dispose()

    return [pscustomobject]@{
        Code = $code
        Ms = $sw.ElapsedMilliseconds
        PeakWsMb = [Math]::Round($peakWs / 1048576.0, 2)
        PeakPmMb = [Math]::Round($peakPm / 1048576.0, 2)
        Out = $txt
    }
}

function Median([double[]]$Vals) {
    $s = $Vals | Sort-Object
    $n = $s.Count
    if ($n -eq 0) { return 0.0 }
    if (($n % 2) -eq 1) { return [double]$s[[int]($n / 2)] }
    return ([double]$s[($n / 2) - 1] + [double]$s[$n / 2]) / 2.0
}

$tmpRoot = Join-Path ([IO.Path]::GetTempPath()) ("wb-space-bench-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tmpRoot -Force | Out-Null

try {
    $contBefore = Get-HostContention
    Write-Host "Host contention before: CPU=$($contBefore.cpu_pct)% Disk=$($contBefore.disk_pct)% LockAcquired=$lockAcquired (waited ${lockWaitedMs}ms)"

    $cachePath = Join-Path $tmpRoot 'bench-apps-cache.json'
    $wbColdMs = @(); $wbColdWs = @()
    $wbLastInv = $null
    for ($t = 0; $t -lt 3; $t++) {
        Remove-Item -LiteralPath $cachePath -Force -ErrorAction SilentlyContinue
        $r = Measure-Exe $SetupExe @('apps-list', '--cold', '--cache', $cachePath)
        if ($r.Code -ne 0) { throw "wb-setup cold scan failed: $($r.Code)" }
        $wbColdMs += $r.Ms
        $wbColdWs += $r.PeakWsMb
        $wbLastInv = $r.Out | ConvertFrom-Json
    }

    $wbWarmMs = @(); $wbWarmWs = @()
    for ($t = 0; $t -lt 5; $t++) {
        $r = Measure-Exe $SetupExe @('apps-list', '--cache', $cachePath)
        if ($r.Code -ne 0) { throw "wb-setup warm scan failed: $($r.Code)" }
        $wbWarmMs += $r.Ms
        $wbWarmWs += $r.PeakWsMb
    }

    $wbIncRes = Measure-Exe $SetupExe @('apps-refresh', '--source', 'hkcu', '--cache', $cachePath)
    $wbIncJson = $wbIncRes.Out | ConvertFrom-Json

    $wbWatchRes = Measure-Exe $SetupExe @('apps-watch-probe', '--ms', '3000')
    $wbWatchJson = $wbWatchRes.Out | ConvertFrom-Json
    $wbIdleCpuPct = [Math]::Round(($wbWatchJson.cpu_us / 3000000.0) * 100.0, 4)

    $winColdMs = @(); $winColdWs = @()
    $winScript = @'
$ErrorActionPreference='SilentlyContinue'
$regPaths = @(
  'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*',
  'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*',
  'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*'
)
$arp = foreach($p in $regPaths) {
  Get-ItemProperty $p | Where-Object {
    $_.DisplayName -and ($_.SystemComponent -ne 1) -and (-not $_.ParentKeyName) -and
    ($_.UninstallString -or $_.QuietUninstallString) -and
    ($_.ReleaseType -notin @('Update','Security Update','Hotfix'))
  } | ForEach-Object { [pscustomobject]@{ key = "$($_.PSParentPath)|$($_.PSChildName)"; name = $_.DisplayName; msi = ($_.WindowsInstaller -eq 1 -or $_.UninstallString -match 'msiexec') } }
}
$appx = Get-AppxPackage | Where-Object { -not $_.IsFramework -and -not $_.IsResourcePackage -and $_.SignatureKind -ne 'System' } | ForEach-Object {
  [pscustomobject]@{ pkg = $_.PackageFullName; name = $_.Name }
}
[pscustomobject]@{ arp = @($arp); appx = @($appx) } | ConvertTo-Json -Compress -Depth 4
'@
    $winScriptFile = Join-Path $tmpRoot 'win_inv.ps1'
    [IO.File]::WriteAllText($winScriptFile, $winScript, [Text.Encoding]::UTF8)
    $winTruth = $null
    for ($t = 0; $t -lt 3; $t++) {
        $r = Measure-Exe 'powershell.exe' @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $winScriptFile)
        $winColdMs += $r.Ms
        $winColdWs += $r.PeakWsMb
        if ($r.Out) { $winTruth = $r.Out | ConvertFrom-Json }
    }

    $sysSettingsWs = $null
    $ssProc = Get-Process -Name SystemSettings -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($ssProc) { $sysSettingsWs = [Math]::Round($ssProc.WorkingSet64 / 1048576.0, 2) }

    $wbArpNames = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $wbMsixPkgs = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($a in $wbLastInv.apps) {
        if ($a.source_kind -eq 'msix') { [void]$wbMsixPkgs.Add($a.package_full_name) }
        else { [void]$wbArpNames.Add($a.name.Trim()) }
    }
    $winArpNames = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($x in $winTruth.arp) { [void]$winArpNames.Add($x.name.Trim()) }
    $winMsixPkgs = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($x in $winTruth.appx) { [void]$winMsixPkgs.Add($x.pkg) }

    $arpMatched = 0
    foreach ($n in $winArpNames) { if ($wbArpNames.Contains($n)) { $arpMatched++ } }
    $msixMatched = 0
    foreach ($p in $winMsixPkgs) { if ($wbMsixPkgs.Contains($p)) { $msixMatched++ } }
    $msixExtra = @()
    foreach ($p in $wbMsixPkgs) { if (-not $winMsixPkgs.Contains($p)) { $msixExtra += $p } }
    $msixMissing = @()
    foreach ($p in $winMsixPkgs) { if (-not $wbMsixPkgs.Contains($p)) { $msixMissing += $p } }

    # Isolated C: temp fixture for conservative disk benchmark (keeps heavy I/O off F:)
    $benchDir = Join-Path $tmpRoot 'disk_bench'
    New-Item -ItemType Directory -Path $benchDir -Force | Out-Null
    $rng = [System.Random]::new(42)
    $chunk = New-Object byte[] 16384
    $rng.NextBytes($chunk)
    for ($d = 0; $d -lt 15; $d++) {
        $sub = Join-Path $benchDir ("proj_$d\target")
        New-Item -ItemType Directory -Path $sub -Force | Out-Null
        for ($f = 0; $f -lt 100; $f++) {
            $p = Join-Path $sub ("f_$f.bin")
            if ($f -lt 5) {
                [IO.File]::WriteAllBytes($p, $chunk)
            } else {
                $b = New-Object byte[] (512 + ($d * 17 + $f * 31) % 4096)
                $b[0] = [byte]($d + 1); $b[1] = [byte]$f
                [IO.File]::WriteAllBytes($p, $b)
            }
        }
    }

    $wbDiskScan = Measure-Exe $DiskExe @('scan', $benchDir)
    $wbSpaceScan = Measure-Exe $DiskExe @('space-scan', $benchDir, '--no-system-caches', '--dup-min-bytes', '1024')
    $wbDupScan = Measure-Exe $DiskExe @('duplicates', $benchDir, '--min-bytes', '1024')
    $psDiskSw = [Diagnostics.Stopwatch]::StartNew()
    $psSum = (Get-ChildItem -LiteralPath $benchDir -Recurse -File | Measure-Object -Property Length -Sum)
    $psDiskSw.Stop()

    $contAfter = Get-HostContention

    $report = [ordered]@{
        generated_utc = (Get-Date).ToUniversalTime().ToString('o')
        serialization = [ordered]@{
            lock_path = $lockPath
            lock_acquired = $lockAcquired
            lock_wait_ms = $lockWaitedMs
        }
        contention = [ordered]@{
            before = $contBefore
            after = $contAfter
        }
        installed_apps = [ordered]@{
            winblood_cold_ms_median = [Math]::Round((Median $wbColdMs), 1)
            winblood_cold_ms_trials = $wbColdMs
            winblood_warm_ms_median = [Math]::Round((Median $wbWarmMs), 1)
            winblood_warm_ms_trials = $wbWarmMs
            winblood_incremental_hkcu_ms = $wbIncJson.elapsed_ms
            winblood_cold_peak_ws_mb = [Math]::Round((Median $wbColdWs), 2)
            winblood_warm_peak_ws_mb = [Math]::Round((Median $wbWarmWs), 2)
            winblood_watcher_idle_cpu_us_3s = $wbWatchJson.cpu_us
            winblood_watcher_idle_cpu_pct = $wbIdleCpuPct
            winblood_watcher_peak_ws_mb = $wbWatchRes.PeakWsMb
            windows_ps_cold_ms_median = [Math]::Round((Median $winColdMs), 1)
            windows_ps_cold_ms_trials = $winColdMs
            windows_ps_peak_ws_mb = [Math]::Round((Median $winColdWs), 2)
            windows_systemsettings_resident_ws_mb = $sysSettingsWs
            speedup_cold_vs_windows_ps = if ((Median $wbColdMs) -gt 0) { [Math]::Round((Median $winColdMs) / (Median $wbColdMs), 2) } else { 0 }
            speedup_warm_vs_windows_ps = if ((Median $wbWarmMs) -gt 0) { [Math]::Round((Median $winColdMs) / (Median $wbWarmMs), 2) } else { 0 }
            counts = [ordered]@{
                winblood_total = $wbLastInv.total_count
                winblood_win32 = $wbLastInv.win32_count
                winblood_msi = $wbLastInv.msi_count
                winblood_msix = $wbLastInv.msix_count
                windows_arp_unique_names = $winArpNames.Count
                windows_appx_nonfw_nonsys = $winMsixPkgs.Count
            }
            accuracy = [ordered]@{
                arp_matched = $arpMatched
                arp_recall_pct = if ($winArpNames.Count -gt 0) { [Math]::Round(($arpMatched * 100.0) / $winArpNames.Count, 2) } else { 100.0 }
                msix_matched = $msixMatched
                msix_recall_pct = if ($winMsixPkgs.Count -gt 0) { [Math]::Round(($msixMatched * 100.0) / $winMsixPkgs.Count, 2) } else { 100.0 }
                msix_missing_count = $msixMissing.Count
                msix_extra_count = $msixExtra.Count
                msix_missing_sample = @($msixMissing | Select-Object -First 8)
                msix_extra_sample = @($msixExtra | Select-Object -First 8)
            }
        }
        disk_space_management = [ordered]@{
            fixture_files = $psSum.Count
            fixture_bytes = $psSum.Sum
            winblood_disk_scan_ms = $wbDiskScan.Ms
            winblood_disk_scan_peak_ws_mb = $wbDiskScan.PeakWsMb
            winblood_space_scan_ms = $wbSpaceScan.Ms
            winblood_space_scan_peak_ws_mb = $wbSpaceScan.PeakWsMb
            winblood_duplicates_ms = $wbDupScan.Ms
            winblood_duplicates_peak_ws_mb = $wbDupScan.PeakWsMb
            powershell_recurse_sum_ms = $psDiskSw.ElapsedMilliseconds
        }
    }

    $outDir = Split-Path -Parent $OutJson
    if ($outDir -and -not (Test-Path $outDir)) { New-Item -ItemType Directory -Path $outDir -Force | Out-Null }
    $json = $report | ConvertTo-Json -Depth 6
    [IO.File]::WriteAllText($OutJson, $json, [Text.Encoding]::UTF8)
    Write-Host "Benchmark saved to $OutJson"
    Write-Host $json
} finally {
    if ($null -ne $lockStream) { $lockStream.Close(); $lockStream.Dispose() }
    if (Test-Path $tmpRoot) { Remove-Item -LiteralPath $tmpRoot -Recurse -Force -ErrorAction SilentlyContinue }
}
