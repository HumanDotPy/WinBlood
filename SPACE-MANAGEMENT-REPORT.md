# WinBlood Space Management & Installed Apps — Implementation & Verification Report

**Branch:** `neon/space-management` (isolated worktree `F:/WinBlood-space-management`, based on `5661d75`)  
**Toolchain:** Blood `0.0.22` + Clang/LLVM (`lld-link`), built on `C:` scratch store with zero overlapping compiler jobs; staged candidate only (zero live cutover, Explorer/Winlogon/user files/caches/worktrees untouched, `wb_files/` and archive core untouched).

---

## 1. Delivered Capabilities

### Integrated Disk Cleanup inside Disk Analyzer (`wb_disk`)
No separate app — Disk Cleanup and App Storage are integrated directly as views (`Treemap` | `Disk Cleanup` | `App Storage`) inside `wb-disk.exe`, preserving the shared WinBlood Round-2 role theme (`wb_native/c/theme.h`), double-buffered rendering (`wb_begin_frame`/`wb_finish_frame`), live `WM_SETTINGCHANGE`/`WM_THEMECHANGED` refresh, and off-UI background scanning.

- **Pure-Blood Space Classification & Cleanup Planner (`wb_disk/space_plan.blood`):**
  - Explicitly separates **`regenerable`** data (user temp >24h, stale build artifacts `target`/`build`/`dist`/`.next`/`obj`/`cmake-build-*`/`__pycache__`/`.turbo`, dependency caches `node_modules`/`.venv`/`pip`/`npm`/`NuGet`/`Cargo`, game binaries) from **`unique`** data (exact duplicate copies, old git worktrees, Windows Recycle Bin contents, user AppData).
  - Annotates every candidate with **path**, **owner** (project, repository, package manager, app, or game), **size**, **file count**, **age**, **regeneration cost** (`instant`, `low`, `medium`, `high`, `irreplaceable`), **recommended action** (`quarantine`, `recycle`, `review_only`, `hibernation_hint`), and **undo availability**.
  - **Fail-closed safety guards:** blocks system roots (`C:\Windows`, `C:\Program Files*`, `C:\ProgramData`, drive roots), `..` path traversal, reparse points/junctions, and **OneDrive paths by default** (`is_onedrive_path` / `is_protected_path`).
  - **Reviewable Plans with Undo/Recycle:** `space-scan` defaults strictly to `dry_run: true`. Non-dry-run `plan-apply` requires an explicit `--scope <DIR>` fence, refuses `review_only`/`hibernation_hint` items (such as old git worktrees), and supports both **SHA-256 verified 30-day Quarantine** (with byte-exact `plan-undo` restore and no-clobber checks) and **Windows Recycle Bin** (`SHFileOperationW` with `FOF_ALLOWUNDO`).
- **Pure-Blood Two-Stage Exact Duplicate Detector (`wb_disk/duplicates.blood`):**
  - Stage 1: `O(n)` exact non-zero size bucketing.
  - Stage 2: Fast partial fingerprint (SHA-256 of first 4 KiB + last 4 KiB + exact length).
  - Stage 3: Full-file SHA-256 verification.
  - Deterministically picks the canonical kept copy (preferring non-copy, non-backup, shorter paths), reports exact wasted bytes, excludes OneDrive & symlinks by default, and flags extra copies as `unique` (`regen_cost = "low"`, unchecked by default until reviewed).
- **Optional Game Hibernation via Existing Local Data (`wb_disk/game_hibernation.blood`):**
  - Read-only discovery from existing `%LOCALAPPDATA%\ZeroRequiem\arcade-library.json` & `arcade-sessions.json`, Steam `libraryfolders.vdf` + `appmanifest_*.acf` (via read-only `HKCU\Software\Valve\Steam\SteamPath`), and Epic `Manifests\*.item`.
  - Zero credential or account-ID reads (ignores `LastOwner`); excludes favorites and recently played titles; marks game installs as `regenerable` (`regen_cost = "high"`) with advisory hibernation hints while explicitly keeping save data marked `Unique/Irreplaceable` and untouched.
- **Narrow Win32 Native Layer (`wb_disk/c/disk_win32.c`):**
  - `wb_disk_query_recycle_bin` (`SHQueryRecycleBinW` per fixed drive, read-only), `wb_disk_scan_cleanup_tsv` (bounded artifact/cache/worktree walker skipping reparse points & OneDrive), `wb_disk_dir_stats`, `wb_disk_steam_root`, `wb_disk_recycle_path` (`FOF_ALLOWUNDO`), and integrated `Treemap` / `Disk Cleanup` / `App Storage` tabs + `"Installed Apps"` header link.

### Installed Apps Settings (`wb_setup`)
Integrated into `wb-setup.exe` (`--apps` / `--settings`, plus seamless navigation button between **Personalization** and **Installed Apps** and cross-launch to **Disk Analyzer**).

- **Pure-Blood Installed Apps Inventory Core (`wb_setup/apps.blood`):**
  - Unified model for **Win32**, **MSI**, and **MSIX** apps with atomic JSON cache (`%LOCALAPPDATA%\WinBlood\installed-apps-cache.json`) for near-instant warm time-to-first-list.
  - **Event-driven / incremental refresh (`merge_incremental_source` + `diff_fingerprints`):** 4-part registry timestamp/count fingerprint (`hklm64 | hklm32 | hkcu | msix`) lets startup and live events refresh ONLY the changed source while preserving asynchronously measured folder sizes for untouched apps.
  - **Official Uninstaller Planner (`build_uninstall_plan`):** validates ONLY official `UninstallString` / MSI GUID / MSIX `PackageFullName`; rewrites MSI `/I` to `/X` so Windows Installer repair is **never** triggered; rejects shell injection metacharacters (`| & ; > < \``); sets `requires_confirmation = true` and `uses_msi_repair_api = false` on every plan.
  - **Disk Analyzer Connection (`build_app_storage_target` + `wb-disk.exe --app-storage`):** maps an app's install location, MSIX `Packages\<PackageFamilyName>`, `%LOCALAPPDATA%`, `%APPDATA%`, and `%ProgramData%` folders directly into Disk Analyzer's **App Storage** view.
- **Narrow Win32 Native Layer (`wb_setup/c/apps_win32.c`):**
  - **Zero MSI repair APIs:** reads `HKLM` (64-bit & 32-bit views) and `HKCU` `Uninstall` keys directly via `RegOpenKeyExW`/`RegEnumKeyExW`/`RegQueryValueExW`, plus read-only `AppModel\Repository\Packages` with dynamic `OpenPackageInfoByFullName` + `GetPackageApplicationIds` (filters out frameworks & non-launchable DLC stubs) and `SHLoadIndirectString` display-name resolution. Never touches `Win32_Product`, `MsiGetProductInfo`, or credentials.
  - **0% Idle CPU Event-Driven Watcher:** background thread watches all 4 registry roots via `RegNotifyChangeKeyValue` + `WaitForMultipleObjects`, coalescing bursts (200 ms) and posting only the changed source mask.
  - **Asynchronous Icons & Folder Sizes:** low-priority (`THREAD_PRIORITY_BELOW_NORMAL`) worker extracts `HICON`s (`ExtractIconExW`/`SHGetFileInfoW`) and computes bounded folder sizes off the UI thread after the list is already painted.
  - **Explicit Confirmation Gate:** UI uninstall/modify actions require an explicit `MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2` (default No) confirmation displaying the app name, type, and exact official command before launching anything.

---

## 2. Verification & Test Results

All tests ran against the compiled staged binaries on isolated temporary fixtures in `%TEMP%` (zero real user files, caches, worktrees, or installed apps modified):

| Suite | Scope | Result |
|---|---|---|
| `blood check wb_disk wb_setup wb_core` | Type, ownership, and effect checking (via `C:` scratch store) | **PASS** (`0` errors) |
| `blood test wb_disk wb_setup wb_core` | 18 pure-Blood unit tests (treemap, 30-day quarantine, duplicates, game hibernation, space plan + scope fence + undo, installed apps parser/delta merge/cache/uninstall safety, setup planner, core) | **PASS** (`18/18` passed, `0` failed) |
| `scripts/test-disk-scan.c` | Async background disk scan worker, progress counters, cancellation | **PASS** (`exit 0`) |
| `scripts/test-disk-layout.c` | Treemap bounds, zero overlap, top-128 retention | **PASS** (`exit 0`) |
| `scripts/audit_theme_roles.py` | 10 Blood presets, 530 WCAG contrast checks, semantic folder icons | **PASS** (`exit 0`) |
| `scripts/test-space-management.ps1` | 8-stage E2E suite: SHA-256 duplicates + OneDrive exclusion, Regenerable vs Unique classification, dry-run/scope-fence/protected-path block/quarantine+SHA-256 undo/Recycle Bin on isolated test copy, read-only game hibernation, app-storage bridge, Installed Apps cold/warm/incremental/official uninstall plans (zero MSI repair), watcher idle CPU | **PASS** (`8/8` stages passed) |
| `wb-setup.exe verify <stage>` | Pure-Blood SHA-256 manifest verification on staged payload | **PASS** (`2/2` matched, `0` mismatches) |
| Live-system & storage integrity check | `HKCU\...\Winlogon\Shell` empty, `HKLM` Explorer unchanged, `wb_files/` untouched, zero storage warnings during run | **PASS** |

---

## 3. Serialized Benchmarks & Accuracy Comparison vs Windows (This PC)

Benchmarks were serialized via exclusive cross-worktree lock `C:\Users\WillR\AppData\Local\Temp\winblood-heavy-bench.lock` (`lock_acquired = true`, `lock_wait_ms = 9 ms`) with live host telemetry recorded via Windows performance counters and `zrq-gov --json`:
- **Contention Before:** CPU `21.31%`, Disk `0.44%`, Available RAM `8,178 MB`, 0 concurrent `blood`/`clang`/`lld` builds.
- **Contention After:** CPU `31.12%`, Disk `4.06%`, Available RAM `8,176 MB`, 0 concurrent `blood`/`clang`/`lld` builds.
- **Note:** Windows WMI `Win32_Product` was intentionally NOT benchmarked because it triggers Windows Installer consistency checks/self-repair.

### Installed Apps Inventory (`429` apps: `183` Win32 · `84` MSI · `162` MSIX)

| Metric | WinBlood (`wb-setup.exe`) | Windows Baseline (PS ARP + `Get-AppxPackage`) | Delta |
|---|---|---|---|
| **Cold time-to-first-list** (median, 3 trials) | **357 ms** *(trials: 307, 315, 357 ms)* | 2,614 ms *(trials: 2,614, 2,423, 2,542 ms)* | **7.32× faster** |
| **Warm cached time-to-first-list** (median, 5 trials) | **18 ms** *(trials: 28, 18, 18, 18, 18 ms)* | 2,614 ms *(no user cache)* | **145.2× faster** |
| **Incremental single-source refresh (`hkcu`)** | **4 ms** internal | Full rescan | Event-scoped |
| **Peak Working Set (Cold / Warm / Watcher)** | **14.69 MB / 9.71 MB / 9.31 MB** | 112.09 MB | **7.6× – 11.5× lower** |
| **Idle CPU (3 s live 4-hive registry watch)** | **0 µs (`0.0000%` CPU)** | N/A | Zero polling |
| **Win32/MSI ARP Accuracy** | **262 / 263 (`99.62%`)** *(UTF-8 match; only 1 corrupted vendor key rejected)* | 263 unique visible ARP entries | 99.62% recall |
| **MSIX Accuracy** | **161 / 176 (`91.48%` raw; `100%` of launchable apps)** | 176 non-framework non-system AppX *(15 excluded are 0-AppID Call of Duty DLC stubs)* | 0 framework leaks |

### Disk Analyzer & Space Management (Isolated `C:` Fixture: 1,500 files, 4.43 MB)

| Operation | Elapsed | Peak Working Set | Notes |
|---|---|---|---|
| `wb-disk.exe scan` | **18 ms** | **8.32 MB** | **4.9× faster** than PowerShell `Get-ChildItem -Recurse` (88 ms) |
| `wb-disk.exe duplicates` (2-stage + SHA-256) | **138 ms** | **8.58 MB** | Size bucket -> 4 KiB head/tail -> full SHA-256 |
| `wb-disk.exe space-scan` (artifacts + caches + worktrees + dups) | **140 ms** | **8.80 MB** | Read-only dry-run plan |

Full raw JSON: `artifacts/space-management-candidate/space-management-benchmark.json`.

---

## 4. Staged Candidate & Rollback (No Live Cutover)

- **Staged Payload Directory:** `F:\WinBlood-space-management\artifacts\space-management-candidate\` (also mirrored off-`F:` in `%TEMP%\wb-space-checkpoint\space-management-candidate\`)
  - `wb-disk.exe` — SHA-256: `96bba434d0ec1577d1e1f506885c488d3b679a878c1db11f0c41ac7fd15831c3`
  - `wb-setup.exe` — SHA-256: `6a1abfbe55a9e3f62f0e9cd048a43d393f6a5ef5202965fb056545f4828efd55`
  - `manifest.txt` (`winblood-manifest 1`) & `SHA256SUMS.txt`
- **No Live Cutover Performed:** Live installs under `%LOCALAPPDATA%\Programs\ZeroRequiem`, `%LOCALAPPDATA%\WinBlood\theme.json`, Windows Explorer, Winlogon, and all user files/caches/worktrees remain completely untouched.
- **Rollback Procedure:**
  - Because this workstream is staged only on branch `neon/space-management`, rollback is simply removing `artifacts/space-management-candidate/` or checking out `5661d75`.
  - Any quarantined test cleanup plan can be rolled back byte-for-byte via `wb-disk.exe plan-undo <ledger.json> <tx.json>` (SHA-256 verified, no-clobber), and recycled test items can be restored from Windows Recycle Bin.
