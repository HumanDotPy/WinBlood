# WinBlood Space Management & Installed Apps — End-to-End Verification Suite
# Exercises compiled `wb-disk.exe` and `wb-setup.exe` strictly on isolated temp fixtures
# and read-only system queries. NEVER deletes real user files, caches, or worktrees,
# NEVER invokes MSI repair APIs, and NEVER executes any real uninstall.
param(
    [Parameter(Mandatory)][string]$DiskExe,
    [string]$SetupExe,
    [switch]$CleanupOnly
)
$ErrorActionPreference = 'Stop'

function Invoke-Cli([string]$Exe, [string[]]$ArgList, [int]$ExpectCode = 0) {
    $argStr = ($ArgList | ForEach-Object {
        if ($_ -match '\s') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ }
    }) -join ' '
    $psi = [Diagnostics.ProcessStartInfo]::new($Exe, $argStr)
    if ($CleanupOnly) { $psi.EnvironmentVariables["LOCALAPPDATA"] = Join-Path $root "local-fixture" }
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
    $code = $p.ExitCode
    $txt = $outTask.GetAwaiter().GetResult().Trim()
    $err = $errTask.GetAwaiter().GetResult().Trim()
    $p.Dispose()
    if ($code -ne $ExpectCode) {
        throw "$Exe $argStr exited $code (expected $ExpectCode). Out=$txt Err=$err"
    }
    return [pscustomobject]@{ Code = $code; Out = $txt; Err = $err; Ms = $sw.ElapsedMilliseconds }
}

if (!$CleanupOnly -and !$SetupExe) { throw "Supply SetupExe or use -CleanupOnly" }
$root = Join-Path (Resolve-Path "$PSScriptRoot/..") ("wb-space-e2e-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $root -Force | Out-Null

try {
    Write-Host "[1/8] Creating isolated Space Management fixture under $root"
    $ws = Join-Path $root 'workspace'
    $projTarget = Join-Path $ws 'proj_alpha\target'
    $projNode   = Join-Path $ws 'proj_alpha\node_modules'
    $oldWt      = Join-Path $ws 'proj_alpha-old-wt'
    $docs       = Join-Path $ws 'docs'
    $backup     = Join-Path $ws 'backup'
    $onedrive   = Join-Path $ws 'OneDrive'
    $fakeApp    = Join-Path $root 'fake_app'
    foreach ($d in @($projTarget, $projNode, $oldWt, $docs, $backup, $onedrive, $fakeApp)) {
        New-Item -ItemType Directory -Path $d -Force | Out-Null
    }

    $blob1 = New-Object byte[] (1200 * 1024)
    $blob2 = New-Object byte[] (1100 * 1024)
    $rng = [System.Random]::new(1337)
    $rng.NextBytes($blob1)
    $rng.NextBytes($blob2)
    [IO.File]::WriteAllBytes((Join-Path $projTarget 'artifact.bin'), $blob1)
    [IO.File]::WriteAllBytes((Join-Path $projNode 'pkg.bin'), $blob2)
    [IO.File]::WriteAllText((Join-Path $oldWt '.git'), "gitdir: F:/fake/proj_alpha/.git/worktrees/proj_alpha-old-wt`n")
    [IO.File]::WriteAllText((Join-Path $oldWt 'notes.txt'), 'uncommitted draft worktree notes')
    $staleDate = (Get-Date).AddDays(-40)
    (Get-Item $projTarget).LastWriteTime = $staleDate
    (Get-Item $projNode).LastWriteTime   = $staleDate
    (Get-Item $oldWt).LastWriteTime      = $staleDate

    $dupPayload  = ('WinBlood-Duplicate-Fixture-Block-0123456789' * 200)
    $diffSameLen = ('Different-Content-Same-Byte-Length-98765432' * 200)
    if ($dupPayload.Length -ne $diffSameLen.Length) { throw "Fixture length mismatch" }
    $origDoc = Join-Path $docs 'report.txt'
    $copyDoc = Join-Path $backup 'report_copy.txt'
    $diffDoc = Join-Path $docs 'other_same_size.txt'
    $odDoc   = Join-Path $onedrive 'report.txt'
    [IO.File]::WriteAllText($origDoc, $dupPayload)
    [IO.File]::WriteAllText($copyDoc, $dupPayload)
    [IO.File]::WriteAllText($diffDoc, $diffSameLen)
    [IO.File]::WriteAllText($odDoc, $dupPayload)
    [IO.File]::WriteAllBytes((Join-Path $fakeApp 'app.bin'), $blob1)

    $origCopyHash = (Get-FileHash -Algorithm SHA256 $copyDoc).Hash

    Write-Host "[2/8] Verifying pure-Blood exact duplicate detection & OneDrive exclusion"
    $dupRes = Invoke-Cli $DiskExe @('duplicates', $ws, '--min-bytes', '100')
    $dupJson = $dupRes.Out | ConvertFrom-Json
    if ($dupJson.duplicate_groups -ne 1 -or $dupJson.duplicate_extra_files -ne 1) {
        throw "Expected 1 duplicate group / 1 extra file, got groups=$($dupJson.duplicate_groups) extra=$($dupJson.duplicate_extra_files)"
    }
    if ($dupJson.groups[0].keep_path -ne $origDoc) {
        throw "Expected canonical keep path $origDoc, got $($dupJson.groups[0].keep_path)"
    }
    if ($dupJson.groups[0].copies[1].path -ne $copyDoc) {
        throw "Expected duplicate copy $copyDoc, got $($dupJson.groups[0].copies[1].path)"
    }
    Write-Host "  PASS: 1 exact SHA-256 group, same-size non-dup rejected, OneDrive copy excluded"

    Write-Host "[3/8] Verifying Disk Cleanup scan classification (Regenerable vs Unique, owners, regen cost)"
    $scanRes = Invoke-Cli $DiskExe @('space-scan', $ws, '--no-system-caches', '--dup-min-bytes', '100')
    $plan = $scanRes.Out | ConvertFrom-Json
    if (-not $plan.dry_run) { throw "space-scan must always emit dry_run=true" }
    $artCand = $plan.candidates | Where-Object { $_.category -eq 'build_artifacts' }
    $depCand = $plan.candidates | Where-Object { $_.category -eq 'dependency_caches' }
    $wtCand  = $plan.candidates | Where-Object { $_.category -eq 'old_worktrees' }
    $dCand   = $plan.candidates | Where-Object { $_.category -eq 'duplicates' }
    if (-not $artCand -or $artCand.data_class -ne 'regenerable' -or $artCand.owner -ne 'proj_alpha') {
        throw "Build artifact classification mismatch: $($artCand | ConvertTo-Json -Compress)"
    }
    if (-not $depCand -or $depCand.data_class -ne 'regenerable') {
        throw "Dependency cache classification mismatch"
    }
    if (-not $wtCand -or $wtCand.data_class -ne 'unique' -or $wtCand.regen_cost -ne 'irreplaceable' -or $wtCand.selected) {
        throw "Old worktree safety classification mismatch: $($wtCand | ConvertTo-Json -Compress)"
    }
    if (-not $dCand -or $dCand.data_class -ne 'unique' -or $dCand.regen_cost -ne 'low' -or -not $dCand.undo_supported) {
        throw "Duplicate candidate classification mismatch"
    }
    if ($plan.summary.regenerable_bytes -le 0 -or $plan.summary.unique_bytes -le 0) {
        throw "Summary must cleanly separate regenerable and unique bytes"
    }
    Write-Host "  PASS: build_artifacts/dependency_caches=regenerable, worktree=unique/review_only, dup=unique/undoable"

    Write-Host "[4/8] Verifying dry-run, scope-fence safety, SHA-256 quarantine apply, byte-exact Undo, and Recycle Bin"
    $customPlan = [ordered]@{
        plan_id = 'test_plan_1'
        created_unix = 200000
        dry_run = $true
        root_scope = $ws
        summary = $plan.summary
        warnings = @()
        candidates = @(
            @{
                id = 'dup_test_copy'; category = 'duplicates'; data_class = 'unique'; regen_cost = 'low'
                path = $copyDoc; owner = 'backup'; size_bytes = (Get-Item $copyDoc).Length
                file_count = 1; age_days = 0; reason = 'Test duplicate copy'
                recommended_action = 'quarantine'; undo_supported = $true; selected = $true
                group_id = 'g1'; sha256 = $origCopyHash.ToLowerInvariant()
            },
            @{
                id = 'wt_protected'; category = 'old_worktrees'; data_class = 'unique'; regen_cost = 'irreplaceable'
                path = $oldWt; owner = 'proj_alpha'; size_bytes = 100
                file_count = 1; age_days = 40; reason = 'Worktree review only'
                recommended_action = 'review_only'; undo_supported = $false; selected = $true
                group_id = ''; sha256 = ''
            },
            @{
                id = 'sys_blocked'; category = 'temp'; data_class = 'regenerable'; regen_cost = 'instant'
                path = 'C:\Windows\System32\notepad.exe'; owner = 'Windows'; size_bytes = 100
                file_count = 1; age_days = 100; reason = 'Should be blocked'
                recommended_action = 'quarantine'; undo_supported = $true; selected = $true
                group_id = ''; sha256 = ''
            }
        )
    }
    $planFile = Join-Path $root 'test-plan.json'
    [IO.File]::WriteAllText($planFile, ($customPlan | ConvertTo-Json -Depth 6), [Text.Encoding]::UTF8)

    $dryRes = Invoke-Cli $DiskExe @('plan-apply', $planFile, '--dry-run')
    $dryJson = $dryRes.Out | ConvertFrom-Json
    if (-not $dryJson.dry_run -or $dryJson.succeeded -ne 1 -or $dryJson.skipped -ne 1 -or $dryJson.failed -ne 1) {
        throw "Unexpected dry-run result: $($dryRes.Out)"
    }
    if (-not (Test-Path $copyDoc)) { throw "Dry-run modified test copy!" }

    if ($CleanupOnly -and (Test-Path (Join-Path $root "local-fixture"))) { throw "Dry-run created storage" }
    $redirect = Join-Path $root "redirect"
    $null = New-Item -ItemType Junction -Path $redirect -Target $backup
    try {
        $null = Invoke-Cli $DiskExe @("plan-apply", $planFile, "--apply", "--scope", $ws, "--quarantine-dir", $redirect) 1
        if (!(Test-Path $copyDoc) -or (Test-Path (Join-Path $backup "ledger.json"))) { throw "Wrote through a junction" }
    } finally { [IO.Directory]::Delete($redirect) }
    $qDir = Join-Path $root 'quarantine'
    $null = Invoke-Cli $DiskExe @('plan-apply', $planFile, '--apply', '--scope', 'C:\UnrelatedScope', '--quarantine-dir', $qDir) 1
    if (-not (Test-Path $copyDoc)) { throw "Out-of-scope apply modified test copy!" }

    $liveRes = Invoke-Cli $DiskExe @('plan-apply', $planFile, '--apply', '--scope', $ws, '--quarantine-dir', $qDir, '--mode', 'quarantine')
    $liveJson = $liveRes.Out | ConvertFrom-Json
    if ($liveJson.succeeded -ne 1 -or $liveJson.skipped -ne 1 -or $liveJson.failed -ne 1 -or -not $liveJson.undo_available) {
        throw "Unexpected quarantine apply result: $($liveRes.Out)"
    }
    if (Test-Path $copyDoc) { throw "Quarantined file should have moved from source" }
    if (-not (Test-Path $oldWt)) { throw "Review-only worktree must never be removed" }

    $txFile = Join-Path $root 'tx.json'
    [IO.File]::WriteAllText($txFile, $liveRes.Out, [Text.Encoding]::UTF8)
    $ledger = Join-Path $qDir "ledger.json"
    $prior = [IO.File]::ReadAllText($ledger)
    $forged = $prior | ConvertFrom-Json
    $forged.entries[0].stored_path = $origDoc
    [IO.File]::WriteAllText($ledger, ($forged | ConvertTo-Json -Depth 6))
    $null = Invoke-Cli $DiskExe @("plan-undo", $ledger, $txFile) 1
    if ((Test-Path $copyDoc) -or !(Test-Path $origDoc)) { throw "Forged undo changed fixture" }
    [IO.File]::WriteAllText($ledger, $prior)
    [IO.File]::WriteAllText($copyDoc, "concurrent replacement")
    $null = Invoke-Cli $DiskExe @("plan-undo", $ledger, $txFile) 1
    if ([IO.File]::ReadAllText($copyDoc) -ne "concurrent replacement") { throw "Restore overwrote replacement" }
    [IO.File]::Delete($copyDoc)
    $undoRes = Invoke-Cli $DiskExe @('plan-undo', (Join-Path $qDir 'ledger.json'), $txFile)
    $undoJson = $undoRes.Out | ConvertFrom-Json
    if ($undoJson.restored -ne 1 -or $undoJson.failed -ne 0) { throw "Undo failed: $($undoRes.Out)" }
    if (-not (Test-Path $copyDoc)) { throw "Undo did not restore test copy!" }
    if ((Get-FileHash -Algorithm SHA256 $copyDoc).Hash -ne $origCopyHash) { throw "Restored file SHA-256 mismatch!" }

    $recCopy = Join-Path $backup 'disposable_recycle_test.tmp'
    [IO.File]::WriteAllText($recCopy, 'disposable-recycle-test-copy')
    $recPlan = [ordered]@{
        plan_id = 'test_rec_1'; created_unix = 200001; dry_run = $true; root_scope = $ws
        summary = $plan.summary; warnings = @()
        candidates = @(@{
            id = 'rec_1'; category = 'temp'; data_class = 'regenerable'; regen_cost = 'instant'
            path = $recCopy; owner = 'Test'; size_bytes = 28; file_count = 1; age_days = 2
            reason = 'Disposable test copy'; recommended_action = 'recycle'; undo_supported = $true
            selected = $true; group_id = ''; sha256 = ''
        })
    }
    $recPlanFile = Join-Path $root 'rec-plan.json'
    [IO.File]::WriteAllText($recPlanFile, ($recPlan | ConvertTo-Json -Depth 6), [Text.Encoding]::UTF8)
    $recRes = Invoke-Cli $DiskExe @('plan-apply', $recPlanFile, '--apply', '--scope', $ws, '--mode', 'recycle') 1
    $recJson = $recRes.Out | ConvertFrom-Json
    if ($recJson.failed -ne 1 -or $recJson.mode -ne 'recycle' -or !(Test-Path $recCopy)) {
        throw "Recycle test failed: $($recRes.Out)"
    }
    Write-Host "  PASS: dry-run, scope-fence, protected-path block, SHA-256 quarantine+undo, and unsafe recycle refusal verified"

    if ($artCand.selected -or $depCand.selected -or $artCand.recommended_action -ne 'review_only') {
        throw 'Directory was mutable'
    }
    (Get-Item $projTarget).LastWriteTime = (Get-Date).AddDays(-2)
    (Get-Item $projNode).LastWriteTime = Get-Date
    foreach ($days in 0,1,30) {
        $probe = (Invoke-Cli $DiskExe @('space-scan',$ws,'--no-system-caches','--stale-days',$days,'--max-files','0')).Out | ConvertFrom-Json
        if (@($probe.candidates).Count -ne @{0=3;1=2;30=1}[$days]) { throw "Age filter $days failed" }
    }
    foreach ($invalid in '-1','bad','36501','18446744073709551616') {
        $null = Invoke-Cli $DiskExe @('space-scan',$ws,'--no-system-caches','--stale-days',$invalid) 2
    }
    $null = Invoke-Cli $DiskExe @('space-scan',$ws,'--no-system-caches','--stale-days') 2
    $junction = Join-Path $ws 'junction'
    $null = New-Item -ItemType Junction -Path $junction -Target $backup
    try {
        foreach ($target in $backup, (Join-Path $junction 'report_copy.txt'), (Join-Path $backup '..\backup\report_copy.txt')) {
            $recPlan.candidates[0].path = $target
            [IO.File]::WriteAllText($recPlanFile, ($recPlan | ConvertTo-Json -Depth 6), [Text.Encoding]::UTF8)
            foreach ($action in 'recycle','quarantine') {
                $bad = Invoke-Cli $DiskExe @('plan-apply',$recPlanFile,'--apply','--scope',$ws,'--mode',$action,'--quarantine-dir',$qDir) 1
                if (($bad.Out | ConvertFrom-Json).failed -ne 1) { throw "Accepted $target" }
                if ((Get-FileHash $copyDoc).Hash -ne $origCopyHash) { throw 'Fixture damaged' }
            }
        }
    } finally { [IO.Directory]::Delete($junction) }
    if ($CleanupOnly) { Write-Host 'All isolated cleanup checks passed'; return }
    Write-Host "[5/8] Verifying Game Hibernation (read-only) & App Storage bridge"
    $gameRes = Invoke-Cli $DiskExe @('game-hibernation', '--min-days', '0', '--min-mb', '512')
    $games = $gameRes.Out | ConvertFrom-Json
    if ($games -is [array] -and $games.Count -gt 0) {
        if ($games[0].data_class -ne 'regenerable' -or -not ($games[0].save_note -match 'Unique')) {
            throw "Game hibernation metadata invariant mismatch"
        }
    }
    $appStorRes = Invoke-Cli $DiskExe @('app-storage', 'FakeApp', $fakeApp, 'TestPub')
    $appStor = $appStorRes.Out | ConvertFrom-Json
    if ($appStor.total_bytes -lt (1200 * 1024)) { throw "App storage failed to measure install folder: $($appStorRes.Out)" }
    Write-Host "  PASS: game-hibernation ($($games.Count) candidates) and app-storage ($($appStor.total_bytes) B) verified"

    Write-Host "[6/8] Verifying Installed Apps cold/warm inventory, MSI/Win32/MSIX coverage, and zero framework leaks"
    $appCache = Join-Path $root 'installed-apps-cache.json'
    $coldRes = Invoke-Cli $SetupExe @('apps-list', '--cold', '--cache', $appCache)
    $coldInv = $coldRes.Out | ConvertFrom-Json
    if ($coldInv.total_count -lt 20 -or $coldInv.win32_count -lt 5 -or $coldInv.msi_count -lt 1 -or $coldInv.msix_count -lt 5) {
        throw "Unexpected installed apps counts: total=$($coldInv.total_count) win32=$($coldInv.win32_count) msi=$($coldInv.msi_count) msix=$($coldInv.msix_count)"
    }
    $leakedFw = $coldInv.apps | Where-Object { $_.package_full_name -like 'Microsoft.VCLibs.*' -or $_.package_full_name -like 'Microsoft.UI.Xaml.*' }
    if ($leakedFw) { throw "MSIX framework leaked into Installed Apps list!" }

    $warmRes = Invoke-Cli $SetupExe @('apps-list', '--cache', $appCache)
    $warmInv = $warmRes.Out | ConvertFrom-Json
    if ($warmInv.total_count -ne $coldInv.total_count) { throw "Warm cache count diverged from cold scan!" }
    Write-Host "  PASS: cold=$($coldRes.Ms)ms warm=$($warmRes.Ms)ms (total=$($coldInv.total_count): Win32=$($coldInv.win32_count), MSI=$($coldInv.msi_count), MSIX=$($coldInv.msix_count))"

    Write-Host "[7/8] Verifying incremental single-source refresh & official uninstall plan safety (zero repair, zero execution)"
    $incRes = Invoke-Cli $SetupExe @('apps-refresh', '--source', 'hkcu', '--cache', $appCache)
    $incJson = $incRes.Out | ConvertFrom-Json
    if ($incJson.source -ne 'hkcu') { throw "Incremental refresh source mismatch: $($incRes.Out)" }

    $sampleMsi  = $coldInv.apps | Where-Object { $_.source_kind -eq 'msi' } | Select-Object -First 1
    $sampleMsix = $coldInv.apps | Where-Object { $_.source_kind -eq 'msix' } | Select-Object -First 1
    $msiPlan = (Invoke-Cli $SetupExe @('apps-uninstall-plan', $sampleMsi.name, '--cache', $appCache)).Out | ConvertFrom-Json
    if (-not $msiPlan.requires_confirmation -or $msiPlan.uses_msi_repair_api) {
        throw "MSI uninstall plan safety invariant failed: $($msiPlan | ConvertTo-Json -Compress)"
    }
    if ($msiPlan.safe_to_launch -and ($msiPlan.arguments -match '/I' -or $msiPlan.arguments -match '/F')) {
        throw "MSI uninstall plan MUST NEVER emit /I or /F repair flags: $($msiPlan.arguments)"
    }
    $msixPlan = (Invoke-Cli $SetupExe @('apps-uninstall-plan', $sampleMsix.name, '--cache', $appCache)).Out | ConvertFrom-Json
    if (-not $msixPlan.requires_confirmation -or $msixPlan.uses_msi_repair_api) {
        throw "MSIX uninstall plan safety invariant failed"
    }
    $storTarget = (Invoke-Cli $SetupExe @('apps-storage', $sampleMsi.name, '--cache', $appCache)).Out | ConvertFrom-Json
    if ($storTarget.app_name -ne $sampleMsi.name) { throw "apps-storage bridge target mismatch" }
    Write-Host "  PASS: incremental hkcu refresh ($($incJson.elapsed_ms)ms), MSI/MSIX official plans verified (zero repair, confirm-gated)"

    Write-Host "[8/8] Verifying event-driven registry watcher idle CPU (1000ms wait)"
    $watchRes = Invoke-Cli $SetupExe @('apps-watch-probe', '--ms', '1000')
    $watchJson = $watchRes.Out | ConvertFrom-Json
    if (-not $watchJson.ok) { throw "Watcher probe failed: $($watchRes.Out)" }
    if ($watchJson.cpu_us -gt 25000) { throw "Watcher idle CPU too high: $($watchJson.cpu_us) us over 1000ms" }
    Write-Host "  PASS: event-driven watcher consumed $($watchJson.cpu_us) us CPU over 1000ms (~$([Math]::Round($watchJson.cpu_us / 10000.0, 3))% CPU)"

    Write-Host "ALL SPACE MANAGEMENT & INSTALLED APPS E2E TESTS PASSED!"
} finally {
    if (Test-Path $root) {
        Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
    }
}
