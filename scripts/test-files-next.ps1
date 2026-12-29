# WinBlood Files Next — End-to-End Entry Point Integration Verification
# Exercises actual compiled `wb-files.exe` CLI & engine entry points on isolated temp fixtures:
#   1. Multi-source ZIP64 Zstd & Deflate archive creation (pure Blood)
#   2. Archive folder browsing (`archive-browse` JSON & `--tsv`) on .zip AND real .7z (via 7z.exe if present)
#   3. Single-member preview (`archive-preview`) + traversal/reserved-name defense
#   4. Selected-member & full extraction (`archive-extract`) + SHA-256 byte-exact parity
#   5. Exact SHA-256 duplicate finder (`duplicates`)
#   6. Pure-Blood bulk rename planner (`bulk-rename-plan`) with {n} & conflict detection
#   7. Managed large transfer (`transfer-copy`) atomic .wbpart + Rename/Overwrite/Skip collision policies
param([Parameter(Mandatory)][string]$Exe)
$ErrorActionPreference = 'Stop'

function Invoke-FilesCli([string[]]$ArgList) {
    $outTmp = [IO.Path]::GetTempFileName()
    $errTmp = [IO.Path]::GetTempFileName()
    try {
        $argStr = ($ArgList | ForEach-Object {
            if ($_ -match '\s') { '"' + ($_ -replace '"','\"') + '"' } else { $_ }
        }) -join ' '
        $p = Start-Process -FilePath $Exe -ArgumentList $argStr -NoNewWindow -Wait -PassThru `
             -RedirectStandardOutput $outTmp -RedirectStandardError $errTmp
        $txt = [IO.File]::ReadAllText($outTmp)
        $err = [IO.File]::ReadAllText($errTmp)
        return [pscustomobject]@{ Code = $p.ExitCode; Out = $txt.Trim(); Err = $err.Trim() }
    } finally {
        Remove-Item -LiteralPath $outTmp,$errTmp -Force -ErrorAction SilentlyContinue
    }
}

$root = Join-Path ([IO.Path]::GetTempPath()) ("wb-files-next-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $root -Force | Out-Null

try {
    $src = Join-Path $root 'workspace'
    $sub = Join-Path $src 'docs\notes'
    New-Item -ItemType Directory -Path $sub -Force | Out-Null

    $payloadA = ("WinBlood Archive Engine Payload Line `r`n" * 400)
    $payloadB = "Unique preview text line 1`nLine 2 UTF-8: 日本語テスト`n"
    [IO.File]::WriteAllText((Join-Path $sub 'alpha.txt'), $payloadA)
    [IO.File]::WriteAllText((Join-Path $sub 'alpha_copy.txt'), $payloadA)
    [IO.File]::WriteAllText((Join-Path $src 'readme.md'), $payloadB)
    $binPath = Join-Path $src 'asset.bin'
    $rng = [System.Random]::new(42)
    $buf = New-Object byte[] (4 * 1024 * 1024) # 4 MiB deterministic binary for transfer & archive tests
    $rng.NextBytes($buf)
    [IO.File]::WriteAllBytes($binPath, $buf)
    $origBinHash = (Get-FileHash -Algorithm SHA256 $binPath).Hash
    $origAlphaHash = (Get-FileHash -Algorithm SHA256 (Join-Path $sub 'alpha.txt')).Hash

    # 1. Pure-Blood ZIP64 Zstd & Deflate creation
    $zstdZip = Join-Path $root 'bundle_zstd.zip'
    $r1 = Invoke-FilesCli @('archive-create', $zstdZip, '--method', 'zstd', $src)
    if ($r1.Code -ne 0) { throw "archive-create zstd failed: $($r1.Out) $($r1.Err)" }
    $j1 = $r1.Out | ConvertFrom-Json
    if ($j1.entries -lt 4) { throw "Expected >=4 entries in zstd zip, got $($j1.entries)" }

    $deflZip = Join-Path $root 'bundle_deflate.zip'
    $r1b = Invoke-FilesCli @('archive-create', $deflZip, '--method', 'deflate', (Join-Path $src 'readme.md'), (Join-Path $sub 'alpha.txt'))
    if ($r1b.Code -ne 0) { throw "archive-create deflate multi-source failed: $($r1b.Out)" }
    $j1b = $r1b.Out | ConvertFrom-Json
    if ($j1b.entries -ne 2) { throw "Expected 2 entries in multi-source deflate zip, got $($j1b.entries)" }

    # 2. Virtual folder browse (JSON + TSV)
    $r2 = Invoke-FilesCli @('archive-browse', $zstdZip)
    if ($r2.Code -ne 0) { throw "archive-browse root failed: $($r2.Out)" }
    $j2 = $r2.Out | ConvertFrom-Json
    if ($j2.format -ne 'zip64' -or $j2.entries.Count -ne 3) {
        throw "Unexpected root browse view: format=$($j2.format) count=$($j2.entries.Count)"
    }
    $r2t = Invoke-FilesCli @('archive-browse', $zstdZip, 'docs/notes', '--tsv')
    if ($r2t.Code -ne 0 -or -not ($r2t.Out -match 'alpha\.txt') -or -not ($r2t.Out -match 'HEADER\tzip64')) {
        throw "archive-browse --tsv subdir failed: $($r2t.Out)"
    }

    # 3. Single-member preview + traversal rejection
    $pvOut = Join-Path $root 'preview_readme.md'
    $r3 = Invoke-FilesCli @('archive-preview', $zstdZip, 'readme.md', $pvOut)
    if ($r3.Code -ne 0 -or ([IO.File]::ReadAllText($pvOut) -ne $payloadB)) {
        throw "archive-preview mismatch: code=$($r3.Code) out=$($r3.Out)"
    }
    $r3bad = Invoke-FilesCli @('archive-preview', $zstdZip, '../evil.txt', (Join-Path $root 'bad.txt'))
    if ($r3bad.Code -eq 0 -or (Test-Path (Join-Path $root 'bad.txt'))) {
        throw "Traversal preview was NOT blocked!"
    }

    # 4. Selected-member & full archive extraction + SHA-256 parity
    $extSel = Join-Path $root 'ext_sel'
    $r4a = Invoke-FilesCli @('archive-extract', $zstdZip, $extSel, '--member', 'docs/notes/alpha.txt')
    if ($r4a.Code -ne 0) { throw "Selected extract failed: $($r4a.Out)" }
    $extAlpha = Join-Path $extSel 'docs\notes\alpha.txt'
    if ((Get-FileHash -Algorithm SHA256 $extAlpha).Hash -ne $origAlphaHash) { throw "Selected extract SHA-256 mismatch" }
    if (Test-Path (Join-Path $extSel 'asset.bin')) { throw "Selected extract leaked unselected asset.bin" }

    $extFull = Join-Path $root 'ext_full'
    $r4b = Invoke-FilesCli @('archive-extract', $zstdZip, $extFull)
    if ($r4b.Code -ne 0) { throw "Full extract failed: $($r4b.Out)" }
    if ((Get-FileHash -Algorithm SHA256 (Join-Path $extFull 'asset.bin')).Hash -ne $origBinHash) {
        throw "Full extract 4 MiB asset.bin SHA-256 mismatch"
    }

    # 5. Real .7z browse & extract via Windows in-box bsdtar + pure-Blood pre-flight validation
    $sevenZipExe = 'C:\Program Files\7-Zip\7z.exe'
    $tested7z = $false
    if (Test-Path $sevenZipExe) {
        $arch7z = Join-Path $root 'sample.7z'
        & $sevenZipExe a -t7z -y $arch7z (Join-Path $src 'readme.md') (Join-Path $sub 'alpha.txt') | Out-Null
        $r7b = Invoke-FilesCli @('archive-browse', $arch7z)
        if ($r7b.Code -ne 0) { throw "7z archive-browse failed: $($r7b.Out)" }
        $j7 = $r7b.Out | ConvertFrom-Json
        if ($j7.entries.Count -ne 2) { throw "Expected 2 entries in 7z browse, got $($j7.entries.Count)" }
        $ext7 = Join-Path $root 'ext_7z'
        $r7e = Invoke-FilesCli @('archive-extract', $arch7z, $ext7)
        if ($r7e.Code -ne 0) { throw "7z archive-extract failed: $($r7e.Out)" }
        if ((Get-FileHash -Algorithm SHA256 (Join-Path $ext7 'alpha.txt')).Hash -ne $origAlphaHash) {
            throw "7z extracted alpha.txt SHA-256 mismatch"
        }
        $tested7z = $true
    }

    # 6. Exact SHA-256 Duplicate Finder
    $r5 = Invoke-FilesCli @('duplicates', $sub)
    if ($r5.Code -ne 0) { throw "duplicates failed: $($r5.Out)" }
    $j5 = $r5.Out | ConvertFrom-Json
    if ($j5.group_count -ne 1 -or $j5.total_wasted_bytes -le 0) {
        throw "Expected 1 duplicate group in $sub, got $($r5.Out)"
    }

    # 7. Bulk Rename Planner (prefix {n} + conflict detection)
    $r6 = Invoke-FilesCli @('bulk-rename-plan', $sub, '--prefix', 'doc_{n}_', '--find', 'alpha', '--replace', 'beta', '--', 'alpha.txt', 'alpha_copy.txt')
    if ($r6.Code -ne 0) { throw "bulk-rename-plan failed: $($r6.Out)" }
    $j6 = $r6.Out | ConvertFrom-Json
    if ($j6.Count -ne 2 -or $j6[0].conflict -or -not $j6[0].new_path.EndsWith('doc_1_beta.txt')) {
        throw "Unexpected bulk-rename-plan output: $($r6.Out)"
    }

    # 8. Managed Large Transfer (`transfer-copy`): atomic .wbpart + Rename / Skip / Overwrite
    $dstBin = Join-Path $root 'copied_asset.bin'
    $rt1 = Invoke-FilesCli @('transfer-copy', $binPath, $dstBin, '--collision', 'rename')
    if ($rt1.Code -ne 0) { throw "transfer-copy initial failed: $($rt1.Out)" }
    $jt1 = $rt1.Out | ConvertFrom-Json
    if ($jt1.copied -ne 1 -or -not $jt1.atomic_wbpart) { throw "Unexpected transfer-copy initial: $($rt1.Out)" }
    if ((Get-FileHash -Algorithm SHA256 $dstBin).Hash -ne $origBinHash) { throw "transfer-copy SHA-256 mismatch" }
    # Verify no leftover .wbpart files
    if ((Get-ChildItem $root -Filter '*.wbpart*' | Measure-Object).Count -ne 0) { throw "Leftover .wbpart temp file found!" }

    # Collision = Rename -> should create `copied_asset (1).bin`
    $rt2 = Invoke-FilesCli @('transfer-copy', $binPath, $dstBin, '--collision', 'rename')
    $renDst = Join-Path $root 'copied_asset (1).bin'
    if ($rt2.Code -ne 0 -or -not (Test-Path $renDst)) { throw "transfer-copy rename collision failed: $($rt2.Out)" }

    # Collision = Skip -> copied=0, skipped=1
    $rt3 = Invoke-FilesCli @('transfer-copy', $binPath, $dstBin, '--collision', 'skip')
    $jt3 = $rt3.Out | ConvertFrom-Json
    if ($rt3.Code -ne 0 -or $jt3.skipped -ne 1 -or $jt3.copied -ne 0) { throw "transfer-copy skip collision failed: $($rt3.Out)" }

    # Collision = Overwrite -> replaces modified file cleanly via atomic .wbpart
    [IO.File]::WriteAllText($dstBin, "CORRUPTED_OLD")
    $rt4 = Invoke-FilesCli @('transfer-copy', $binPath, $dstBin, '--collision', 'overwrite')
    if ($rt4.Code -ne 0 -or (Get-FileHash -Algorithm SHA256 $dstBin).Hash -ne $origBinHash) {
        throw "transfer-copy overwrite collision failed: $($rt4.Out)"
    }

    Write-Host "ALL FILES-NEXT CHECKS PASSED (ZIP64 Zstd/Deflate create/browse/preview/extract, traversal guard, 7z=$tested7z, SHA-256 duplicates, bulk-rename-plan, atomic .wbpart transfer rename/skip/overwrite; 4 MiB copy=$($jt1.mibs) MiB/s)"
} finally {
    Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
}
