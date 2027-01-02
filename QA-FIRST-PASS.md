# WinBlood QA first pass — 2026-12-28

**Branch:** `qc-first-pass` (worktree `F:/WinBlood/.agents/worktrees/qc-first-pass`)
**Base:** `8898386` on `main`
**Status:** unmerged implementation pass for Astra review. The main checkout and the installed suite were not modified.

## Delivered scope

| Item | Implementation | Primary files |
|---|---|---|
| Task Manager wrong-process safety | Selection is restored only by the same selectable identity. A group, child, flat process and tree row are not interchangeable. Any view/filter/collapse/PID-reuse mismatch clears selection (`selected_row=-1`, `has_selection=0`); there is no numeric-row fallback or default implicit target. | `zrq_gov_tray/c/tm_model.c` |
| Task Manager column readability | Widened Network with enough room for a measured `0% · 0.1 Mbps` total, added ellipsis painting for all header text, and made optional Total WS / GPU Mem columns appear only when the ordinary columns still have breathing room. Services and Startup now render every field as its own DPI-scaled bounded RECT with ellipsis instead of font-dependent spaces/solid format strings. | `zrq_gov_tray/c/tm_model.c`, `zrq_gov_tray/c/tray_win32.c` |
| Plain app identity | Ordinary window titles/menus/catalog text now use Files, Photos, Search, Disk, Disk Cleaner, Task Manager, Bar, Desktop Trial, etc. No Requiem/WinBlood app title remains in the shipped UI strings. Start logo and Settings/Personalization/installer/update system identity remain; trial desktop watermark outside Start was removed. PE `FileDescription` is plain while `ProductName` stays WinBlood.
| Files special folders | Added six vector outline folder icons with restrained semantic colours: Desktop cyan, Downloads teal, Documents slate, Pictures blue, Music coral, Videos violet. Matching is by resolved Known Folder path for rows and nav entries. Ordinary folders continue to use the stock Windows icon unchanged. Files geometry/layout is untouched. Windows also have darker/adaptive icon colours for light looks. | `wb_files/c/files_win32.c` |
| Disk startup / progress / cancel | The window and loading frame are created first. A worker thread recursively scans into its own job buffer; the UI polls atomic folder/file/bytes progress on a 66 ms timer and paints a moving progress rail plus Cancel scan. Navigation/F5/close cancels and joins; stale completion messages are ignored by generation ID. No UI global is touched by the worker. | `wb_disk/c/disk_win32.c`, `README.md` |
| Shared visual system | Blood defaults are now neutral graphite (`#0C0C0E` bg, `#161618` surface, `#222226` panel, `#3B3940` border) with saturated crimson `#DC1F3A`. Native theme derives `accent_text #E66577`, gloss endpoints `#DE2D46` → `#A5172B`, darker selection `#2D2127` and `selection_hi #372028`. Apps consume shared roles; checks/toggles/selected rows are dark tinted surfaces, primary actions use a restrained GDI gloss, and small accent text/icons use `accent_text`. Legacy saved Blood defaults are migrated in memory only. Alternate/predefined themes and custom accent choices remain intact. Files keeps its existing layout and hierarchy. | `wb_core/theme.blood`, `wb_native/c/theme.h`, `wb_native/c/theme.c`, `zrq_ui/c/popup_win32.c`, `wb_setup/c/setup_win32.c`, `zrq_gov_tray/c/tray_win32.c`, `wb_files/c/files_win32.c`, `wb_files/c/photos.c`, `wb_disk/c/disk_win32.c`, `wb_bar/c/bar_win32.c`, `wb_bar/c/desktop.c` |

Packaging side: `packaging/WinBlood.wxs` shortcut labels are plain (`Search`, `Files`, `Photos`, `Disk`, `Task Manager`, `Desktop Trial`, `Desktop Switcher`, `Return to Windows`, `Bar`, `Personalization`, `Check for updates`); `wb_setup/planner.blood` card titles are plain; `packaging/Resources.ps1` stamps plain `FileDescription` values. The Start-menu folder itself remains `WinBlood`; installer/update titles and `WinBlood Personalization` remain system identity.

## Before → after evidence

### Task Manager selection

- **Before (installed binary, QA report):** selecting Edge in paused Apps then clicking Details highlighted `Taskmgr.exe` PID 3580. Source action handlers read the current numeric `selected_row`.
- **After (mock-process regression):** the same transition now clears selection. Sorting across all 14 columns retains only the same group/process identity; filtering out the selected row clears it; clearing the filter does not reselect a row; changing create time for a reused PID clears it; Tree selection is either same PID or cleared. `scripts/test-tm-model.c` passes.
- Action safety is structural: `selected_row=-1` is rejected by paint, End task, context actions, Delete and copy handlers; no destructive action was invoked against a real process in testing.
- **Tool limit:** CUA access to the staged worktree executable timed out, so the staged UI click sequence itself was not repeated. The staged binary launched and reported the plain title `Task Manager`; its model regression is the verification for selection semantics.

### Headers / inventory columns

- **Before:** installed screenshot showed `0% · 0 ...` clipped Network header, cramped `4.0/8G`, and Services names running into State.
- **After:** `test-tm-model.c` uses actual GDI Segoe UI fonts and asserts every total/label fits in Apps, Details and Tree at client widths 1060, 1104, 1184, 1360 and 1600 px. Details at 1060/1104 px hides optional GPU Mem and keeps full Network width; Total WS waits until 1280 logical px. All assertions pass. At 1104 px the measured Network total is 127 px inside the enlarged 136 px column (132 px paint width); Apps uses 140 px. Services/Startup rows draw separate fixed/flexible rects with `DT_END_ELLIPSIS`; every cell is bounded by construction. No live post-change screenshots were available through CUA.

### Plain branding

- **Live staged window titles measured through Win32:** `Disk`, `Task Manager`, `Files`, `Search`; `WinBlood Personalization` retained intentionally. No staged title contains Requiem.
- **Resource-stamped copies of all six UI binaries:** `wb-bar.exe → Bar`, `wb-files.exe → Files`, `wb-disk.exe → Disk`, `wb-setup.exe → Personalization`, `zrq-ui.exe → Search`, `zrq-gov-tray.exe → Task Manager`; all retain `ProductName=WinBlood`.
- **Before:** installed Task Manager title `Requiem Task Manager`, Search title `Requiem Search`, Files title `WinBlood Files`, Photos caption ending `WinBlood Photos`. After source/build: Surfaces/files updated in `zrq_ui`, `zrq_gov_tray`, `wb_files`, `wb_disk`, `wb_bar`, setup catalog and MSI shortcuts. `zrq_ui` catalog quick entry and Search fallback now say `Task Manager`; stale Search settings path copy was replaced with account-local wording.
- **Not live-tested:** Bar overlay window/menus and trial desktop paint (not launched to avoid changing the user's desktop). They compile; string diff shows only plain labels and removal of the desktop watermark.

### Disk cold launch, progress and cancellation

| Measurement | Installed before (QA report) | Staged final build |
|---|---:|---:|
| First visible window | none after 91.3 s | **146 ms** (146–184 ms across three after runs) |
| Process responsive | could not observe a window | true / true |
| CPU observed before close | 59 CPU-s accumulated, no window | 0.016 → 0.766 s in ~0.7 s (earlier after runs 0.047→0.812, 0.031→0.750) |
| Graceful close | had to terminate QA process | 17 ms (15–84 ms across after runs) |

- Three after runs (latest on the committed build) launched `artifacts/qa-first-pass-staging/wb-disk.exe` with no arguments (same cold Start path). Windows appeared with class `WinBloodDiskClass`, title `Disk`, and remained responsive while the background scan consumed CPU. The staged processes were closed via `CloseMainWindow` and exited; installed binaries/processes were untouched.
- `scripts/test-disk-scan.c` builds a disposable nested tree under the test temp directory: asserts 4 children, 600 bytes, largest 500-byte directory, four files, three folders, progress counters. A live second worker over 8,192 disposable files published progress to another thread and was cancelled as soon as progress became visible (1–3 files across runs), with the worker joining in 0 ms; pre-cancelled jobs publish no partial result. All passed and temporary fixtures were removed.
- **Not live-clicked:** the Cancel scan button/UI progress paint were not visually captured because staged-app CUA consent timed out. Their code path and the worker cancellation/progress mechanics are covered above; after-launch window responsiveness and CPU progress are live measurements.

### Shared graphite/crimson appearance

| Role | Before Blood saved/default | After Blood |
|---|---|---|
| bg / surface / panel / border | `#0D0C0E` / `#181619` / `#242125` / `#443D42` | `#0C0C0E` / `#161618` / `#222226` / `#3B3940` |
| raw accent | `#FF5257` | **`#DC1F3A`** |
| accent text on neutral surfaces | raw accent reused as ink | `#E66577` derived for ≥4.5:1 |
| accent gloss endpoints | none | `#DE2D46` → `#A5172B` subtle, ≤1 step white lift |
| selection / selection_hi | flat `~#3F272B` | `#2D2127` / `#372028` |

Measured contrast: white `on_accent` vs base/high/low accent = **4.88 / 4.60 / 7.62 : 1**; derived accent text vs panel = **4.90:1**; body text vs bg = **17.98:1**; muted vs panel = **7.77:1**. Ruby (`#FF92A6`) and Classic (navy) alternate tokens remained unchanged in the native test, with accent ink still ≥4.5:1. `wb_core` tests cover migration of exact legacy defaults, preservation of a custom accent, and unchanged alternate looks.

Treatment applied through shared roles:
- Search query focus/selection borders use raw crimson; active category/hidden controls and selected rows use dark selection gloss; result indicators use lighter crimson; the Preview/Open primary button uses the restrained gloss; no bright flat red pill or pastel accent label remains.
- Personalization theme presets and active toggles share dark selection + crimson edge states; Save/Try/New-folder primary controls use gloss; focus rings remain white. Component picker check marks use the same tokens.
- Task Manager selected toolbar controls share gloss/dark fill, headings/metrics/small accent text use `accent_text`, sparse charts use readable crimson ink, fills stay saturated crimson.
- Files uses `accent_text` only where it previously used accent-coloured text/icons, darker selection fill and raw crimson rails/borders; layout, row height, spacing and hierarchy are unchanged. Photos caption uses readable accent ink.
- Disk/Trial shell/Bar text uses accent ink; Bar Start and trial shell Start use gloss. No per-app hardcoded red hex exists outside shared theme derivation; Files' six semantic special-folder colours are the only new local state palette and cover both dark/light modes.
- **Actual saved profile check:** `%LOCALAPPDATA%/WinBlood/theme.json` held the old Blood defaults. Staged apps were launched against it and it was byte-for-byte unchanged (SHA-256 `2C1C0457984B1CA3…`). `load_theme` upgrades only fields still equal to old shipped defaults in memory; nothing is written until the user saves in Personalization.
- **Not live-visually-verified after change:** no post-change screenshots due CUA consent timeout. The palette values, contrast and staged launch were verified; final subjective visual sign-off on the rendered gloss/icons should be done by Astra or the user on the staged binaries.

## Verification commands and outcomes

Run from the worktree root so relative fixture paths resolve there:

```powershell
# workspace
blood check                     # ok
blood test                      # listed=0 picked=38 executed=21 passed=38 failed=0 skipped=0 refused=0

# new native regressions (clang from Visual Studio/LLVM on PATH)
& 'C:/Program Files/LLVM/bin/clang.exe' -O0 -g scripts/test-tm-model.c -o .blood/test-tm-model.exe -luser32 -lgdi32
./.blood/test-tm-model.exe
# -> task-manager selection identity: PASS
# -> task-manager responsive headers: PASS (all headers/totals fit at 1060..1600px)

& 'C:/Program Files/LLVM/bin/clang.exe' -O0 -g scripts/test-theme-contrast.c -o .blood/test-theme-contrast.exe -luser32 -lgdi32 -ladvapi32 -lshell32
./.blood/test-theme-contrast.exe
# -> Blood tokens accent #DC1F3A; white/base/hi/lo 4.88/4.60/7.62; text/panel 4.90; Ruby/Classic pass

& 'C:/Program Files/LLVM/bin/clang.exe' -O0 -g scripts/test-disk-scan.c wb_native/c/theme.c -o .blood/test-disk-scan.exe -luser32 -lgdi32 -ldwmapi -lshell32 -ladvapi32
./.blood/test-disk-scan.exe
# -> live worker: progress visible at 1–3 files, canceled in 0 ms (run-dependent)
# -> disk async worker core: PASS (nested totals, progress counters, cancellation)
```

Existing native regressions were recompiled and exited 0: `scripts/test-telemetry.c` (rewrite/append flight log plus tm model/CPU folding) and `scripts/test-disk-layout.c` (treemap layout fixture). All six modified apps built successfully from Blood 0.0.22 to `artifacts/qa-first-pass-staging/` (ignored by git): `wb-setup.exe`, `wb-files.exe`, `wb-disk.exe`, `zrq-ui.exe`, `zrq-gov-tray.exe`, `wb-bar.exe`.

Raw captured evidence is under ignored `artifacts/qa-first-pass-evidence/`: `after-build.txt`, `after-blood-check-test.txt`, `after-test-tm-model.txt`, `after-test-theme-contrast.txt`, `after-staged-entrypoints.txt`, `after-packaged-labels.txt`. The prior installed-before report/screenshots remain untouched in the main checkout at `F:/WinBlood/qa-review-2026-12-28.md` and `F:/WinBlood/qa-review-2026-12-28-assets/`.

## Review notes / remaining work for Astra

- Started and closed only staged QA processes; tracked PIDs were used for cleanup. The pre-existing installed tray/search/switcher processes and installed binaries were not modified.
- Packaged copies were resource-stamped separately for metadata verification; the staged launch measurements above used the raw Blood-built binaries in `artifacts/qa-first-pass-staging/`.
- No MSI was built or installed in this pass; shortcut labels were audited by parsing `packaging/WinBlood.wxs`, catalog names by Blood tests, and `Resources.ps1` was exercised on copies.
- CUA staged-app permission timed out for `zrq-ui`; I did not retry after the refusal/timeout or bypass with screenshot automation. Therefore after screenshots and physical clicks on staged Task Manager/Disk cancel were not captured. Recommend a quick manual visual/click pass on the staged folder before merge.
- Out of scope and untouched: broad shell parity, accessibility architecture, Delete/Undo, Search/Disk core algorithm rewrites beyond the bounded changes above, installation, startup shell registration, permissions/protections, live system settings, merge to main.
