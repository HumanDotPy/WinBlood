# WinBlood Files Next — Implementation & Verification Report

**Branch:** `neon/files-archive-next` (isolated worktree `F:/WinBlood-files-next`, based on `neon/qc-pass-2` `d522de0`)  
**Toolchain:** Blood `v0.0.25` + Clang/LLVM (`lld-link`), staged candidate only (zero live system cutover, zero admin changes, Explorer & user folders untouched).

## 1. Delivered Capabilities

### Native Archive Integration (`wb_files/archive.blood` + `files_win32.c`, no separate app)
- **Virtual Archive Folder Browsing:** Double-click / `Enter` or `"Browse archive"` on `.zip` (ZIP32/ZIP64), `.7z`, and `.rar` files opens them directly inside the active WinBlood Files tab (`archive_path!subdir` in address bar & tab history). `Back`, `Forward`, `Up`, filtering, and column sorting work seamlessly inside archives and back out to real OS directories.
- **Pure-Blood ZIP64 Engine:** Full streaming Store (`0`), Deflate-6 (`8`), and Zstd (`93`) creation (`zip64_create_multi`), smart-store entropy/extension bypass, bounded 1 MiB chunked streaming for files ≥16 MiB (Zstd/Store), LFH/CD consistency verification, and CRC-32 verification on decode. Standard Deflate-6 mode preserves universal compatibility with stock Windows Explorer / `.NET ZipFile` even on files ≥16 MiB.
- **Safe `.7z` / `.rar` Read-Only Interop:** Delegates listing/extraction to Windows in-box `bsdtar` (`C:\Windows\System32\tar.exe`, 2-clause BSD) **only after** pure-Blood pre-flight path hardening (`safe_archive_member_path`: rejects `..`, absolute paths, drive letters, UNC, NTFS ADS `:`, control bytes, Windows reserved device names `CON`/`PRN`/`AUX`/`NUL`/`COM1-9`/`LPT1-9`), symlink/hardlink rejection, and zip-bomb ratio/size limits (`ArchiveLimits`).
- **Context Menu Actions:**
  - Inside an archive: `Quick Preview (Space)`, `Extract selected to folder`, `Extract all to folder`, `Extract all here`, `Exit archive`.
  - On OS files/folders: `Browse archive`, `Extract all to folder`, `Extract all here`, `Compress to ZIP (Deflate)`, `Compress to ZIP64 (Zstd - Compact)` (supports single or multi-selection).

### Large Transfer Manager & Interruption Recovery (`wb_files/c/files_copy_mgr.h`)
- **Live Progress Strip (Blood Theme Tokens):** Shown only during active transfers (`Pause`/`Resume`, `Cancel`, live `MiB/s`, `ETA`, file progress, and clickable `On clash: Rename / Overwrite / Skip` policy cycle button).
- **Atomic `.wbpart` Interruption Recovery:** Every transferred file copies via `CopyFileExW` to `<dest>.wbpart.<tid>` and atomically commits via `MoveFileExW(..., MOVEFILE_WRITE_THROUGH)`. Cancellation or I/O failure deletes the `.wbpart` file so half-written destinations are never left behind.
- **CLI Entry Point:** `wb-files.exe transfer-copy <src> <dst> --collision rename|overwrite|skip` exposes the exact same C transfer engine for deterministic regression verification.

### Quick Preview Pane & Non-Blocking Folder Sizes (`wb_files/c/files_preview.h`)
- **Zero-Overhead Lazy Quick Preview (`Space` / toolbar `Preview` toggle):** No worker threads or COM calls until opened.
- **Images, Videos & PDFs:** Async background STA thread uses Windows in-box `IShellItemImageFactory::GetImage` (`SIIGBF_RESIZETOFIT`) for images (`.png`/`.jpg`/`.webp`/`.heic`/`.avif`/etc.), videos (`.mp4`/`.mkv`/`.webm`/`.mov`), and PDFs (`.pdf`), plus bounded UTF-8 text/code excerpts for source/text files.
- **Archive Member Preview:** Extracts bounded members (≤16 MiB) via self-invoked `wb-files.exe archive-preview` into a temp file, previews through the same visual/text pipeline, and cleans up temp files automatically on selection change or close.
- **Non-Blocking Folder Sizes:** `"Calculate folder sizes"` context menu walks subdirectories on a cancellable generation-guarded background thread (reparse-point safe, bounded) and populates folder sizes in-place without stalling UI navigation.

### Daily-Driver Upgrades (`wb_files/c/files_dialogs.h`, `files_transfer.h`, `files_win32.c`)
- **Bulk Rename UI:** Native modal dialog (`Bulk Rename...` when ≥2 items selected) with Prefix (`{n}` counter), Find/Replace, live collision-checked preview (disables Apply on any duplicate/invalid target), and atomic execution via `record_rename()` so `Ctrl+Z` undoes the batch.
- **Exact Duplicate Visibility:** Pure-Blood `find_duplicates_in_dir` groups non-empty files by size first, confirms exact matches via SHA-256 (`wb_core.sha256_file_hex`), and displays a read-only report (`Find exact duplicates (SHA-256)...`; never auto-deletes).
- **Cross-Tab Drag & Drop:** Dragging items onto another non-archive tab header highlights the target tab (`wb.selection_rail`) and routes the native OLE shell drop directly into that tab's folder.
- **Network / Removable Drives & File Associations:** Classifies drives via `GetDriveTypeW` + `GetVolumeInformationW` (`Local`, `USB`, `Net`, `Disc`), refreshes automatically on `WM_DEVICECHANGE` hot-plug events, supports UNC (`\\server\share`) address navigation, and adds native `"Open with..."` (`SHOpenWithDialog`).
- **Strict OneDrive Boundary:** OneDrive is **passive-only** — listed in the sidebar **only** if a local OneDrive directory already exists on disk (`GetFileAttributesW`). Never default storage/location, no forced sign-in, no OneDrive dependency, no redirection, no changes to user folder locations.

## 2. Measured Performance & Benchmark Parity

### Isolated Private-Desktop Benchmark (`scripts/bench-desktop.c`, 8 logical CPUs, 5.0 s settled window)

| Build | Cold Ready | Priv Commit | Working Set | Handles | Threads | Idle CPU (5s) |
|---|---:|---:|---:|---:|---:|---:|
| `neon/qc-pass-2` (`d522de0`) `wb-files.exe` | 62.5 ms | 10.92 MiB | 31.02 MiB | 428 | 12 | 0.000% (0.0 ms) |
| **`neon/files-archive-next` `wb-files.exe`** | **62.2 ms** | **11.13 MiB** | **30.73 MiB** | **430** | **12** | **0.000% (0.0 ms)** |

All new features (archive engine, transfer manager, Quick Preview, folder sizes, duplicate finder) preserve `wb-files.exe`'s ~62 ms cold launch, ~11 MiB private commit, and 0.000% settled idle CPU.

### 65.7 MiB Mixed Corpus Throughput (`35.3 MiB` structured text + `32.0 MiB` random binary, direct `CreateProcessW`)

| Workload | Wall Time | Output Size / Result | Effective Rate |
|---|---:|---|---:|
| Pure-Blood ZIP64-Zstd Create (smart-store + streaming) | **76 ms** | `32.45 MiB` (text 74.5×, binary smart-stored) | **864 MiB/s** |
| Pure-Blood ZIP Deflate-6 Create (Windows-compatible) | **171 ms** | `32.97 MiB` (text 34.7×, verified `.NET ZipFile` OK) | **384 MiB/s** |
| Virtual Archive Folder Browse (`--tsv`) | **17–18 ms** | 2 entries parsed cleanly | — |
| Pure-Blood ZIP64-Zstd Extract (atomic + CRC-32) | **146 ms** | `68,850,496 B` byte-exact | **450 MiB/s** |
| Pure-Blood ZIP Deflate Extract (atomic + CRC-32) | **132 ms** | `68,850,496 B` byte-exact | **498 MiB/s** |
| Managed Transfer (`CopyFileExW` + atomic `.wbpart`) | **43 ms** (`31 ms` copy) | `68,850,496 B`, zero leftover `.wbpart` | **2,118 MiB/s** |

## 3. Verification Gates Passed

- `blood check` — `ok: check` across full workspace.
- `blood test` — **43/43** passed (`wb_files`: 4/4 including ZIP64 create/browse/extract/preview, traversal/ADS/reserved-name defense, exact duplicate finder, batch-rename planner).
- `scripts/test-files-next.ps1` — **PASS** (ZIP64 Zstd/Deflate create/browse/preview/extract, traversal guard, real `.7z` browse & extract via in-box `bsdtar`, SHA-256 duplicates, `bulk-rename-plan`, atomic `.wbpart` transfer `rename`/`skip`/`overwrite`).
- `scripts/test-archive.ps1` — **PASS** (Unicode, 65 MiB, empty dir, collision refusal, locked-member atomic cleanup).
- `scripts/test-files-transfer.ps1` — **PASS** (selection, sorting, filtering, group shell objects, Unicode OLE copy, recycle, safe undo/redo, collision checks).
- `scripts/test-desktop.ps1 -Payload artifacts/files-candidate` — **PASS** (0 px gap across all 3 monitors `96`/`96`/`288` DPI 300% 4K TV, Files grouping, Start launch, Explorer & Winlogon unchanged).
- `scripts/audit_theme_roles.py` — **PASS** (10 Blood presets, 530 contrast checks, semantic folder icons).

## 4. Staged Candidate & Limitations

- Staged payload: `F:/WinBlood-files-next/artifacts/files-candidate/` (with `SHA256SUMS.txt`). Live installs and Explorer defaults were NOT modified.
- **Known Scope Notes:**
  - Encrypted/password-protected `.zip`/`.7z`/`.rar` archives fail closed with a clear status message (interactive password prompt is deferred).
  - Video/PDF preview thumbnails rely on installed Windows Shell thumbnail handlers via `IShellItemImageFactory`; formats without a registered handler gracefully fall back to metadata/text preview.
  - Cross-tab drops route through Windows Shell OLE `IDropTarget` (`Copy`/`Move` follow standard Windows same/cross-volume modifier rules).
