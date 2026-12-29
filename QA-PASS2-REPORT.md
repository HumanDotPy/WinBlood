# WinBlood QC Pass-2 Report (`neon/qc-pass-2`)

**Worktree:** `F:\WinBlood-neon-pass2`  
**Branch:** `neon/qc-pass-2` (branched from Astra's `qc-first-pass` at `d7250c0`)  
**Staged Candidate:** `F:\WinBlood-neon-pass2\artifacts\pass2-candidate\` (resource-stamped v0.3.2, SHA-256 verified)  
**Verified Toolchain:** `blood 0.0.25 (#02fef4fd)` (`F:\blood25-validation\tool\bin`) + Clang/LLD (`C:\Program Files\LLVM\bin`)  
**Scope Constraints Observed:** No VM/license changes, no live logoff/reboot, no primary-shell cutover, no admin/UAC elevation, no edits to `F:\WinBlood` (`main`), Astra's `qc-first-pass` worktree, `%LOCALAPPDATA%\Programs\ZeroRequiem`, or `%LOCALAPPDATA%\WinBlood\theme.json`.

---

## 1. High-Impact Daily-Driver Fixes Completed

| Area | Root Cause Found | Fix Implemented | Files |
|---|---|---|---|
| **Independent Explorer recovery & hung-bar protection** | `packaging/login.c` blocked indefinitely in `WaitForSingleObject(pi.hProcess, INFINITE)` if `wb-bar.exe` froze during startup or runtime; `rescue()` (`--restore-explorer`) did not clear stuck WinBlood Winlogon shell overrides or guarantee `explorer.exe` launch if `wb-login.exe` never ran; `one-login.ps1 -Action Undo` required `-Payload` to match the exact path. | Added `is_winblood_login_cmd()` & `release_any_winblood_login()` in `signin.h` (strictly matches `"<drive>:\...\wb-login.exe" --sign-in-once` or `wb-bar.exe`, refusing foreign shells & injected suffixes). Replaced infinite wait in `login.c` with `monitor_bar_process()` (25 s startup timeout, 12 s runtime hang timeout -> terminates hung bar and launches `explorer.exe`), hardened `rescue()`, made `one-login.ps1 -Action Undo` work without `-Payload`, and added zero-dependency `packaging/WinBlood-Recover-Explorer.cmd` (plain `cmd.exe` + `reg.exe` + `tasklist.exe` + `explorer.exe`, works even if Blood, PowerShell 7, and WinBlood binaries are missing). | `wb_bar/c/signin.h`, `packaging/login.c`, `packaging/WinBlood-Recover-Explorer.cmd`, `scripts/one-login.ps1`, `scripts/test-login.c` |
| **Signed-in coding-agent launch plumbing** | `desktop_launch.h` rejected any `.lnk` containing `%` in target or working directory (`wcschr(..., L'%')`) straight to `ShellExecuteExW`, breaking desktop-local `CreateProcessW` for `%SystemRoot%` / `%LOCALAPPDATA%` shortcuts; `shell:AppsFolder\<AUMID>` also fell back to `ShellExecuteExW`. | Added `expand_env_path()` (`ExpandEnvironmentStringsW` with fail-closed check for unresolved `%`), direct `activate_package()` routing for `shell:AppsFolder\<AUMID>`, and shared read-only `resolve_shortcut_plan()` used by both `open_shortcut()` and tests. Verified `%VAR%` expansion live on a private desktop and dry-run audited all 6 installed coding-agent shortcuts without launching live user apps. | `wb_bar/c/desktop_launch.h`, `scripts/test-desktop-launch.c` |
| **300%-DPI 4K TV & mixed-DPI edges** | On ZeroRequiem's real 3-monitor topology (`Mon 0` `2560×1440 @ 96 DPI`, `Mon 1` `2560×1440 @ 96 DPI`, `Mon 2` `3840×2160 @ 288 DPI` / `300%` 4K TV above): (1) `zrq-ui` sized Search using stale `g_dpi` before moving to a different-DPI monitor and lacked a `WM_SIZE` handler to keep its `EDIT` child inside resized bounds; (2) `wb-bar` `calendar_popup` did not clamp position/size to monitor work area; (3) `wb-setup --personalize` (`UNAWARE_GDISCALED` `696×698`) scaled to `2094 px > 2016 px` work height on the 300% 4K TV, clipping `Save`/`Cancel` behind the taskbar. | (1) `popup_win32.c`: dynamic `GetDpiForMonitor` + `wb_layout_dpi` before initial placement, clamped `WM_DPICHANGED`, and added `WM_SIZE` edit reflow; (2) `desktop.c`: clamped `calendar_popup` & `toggle_start` inside monitor work area and added testing-only `WM_APP+96` for per-display Start geometry assertions; (3) `setup_win32.c`: tightened Personalization height `698 -> 646` (`646 × 3 = 1938 <= 2016 px`, 78 px spare on 300% 4K TV) and centered within `mi.rcWork`. | `zrq_ui/c/popup_win32.c`, `wb_bar/c/desktop.c`, `wb_setup/c/setup_win32.c`, `scripts/test-desktop.c` |
| **Fresh-worktree test script robustness** | `scripts/one-login.ps1` and `scripts/test-desktop.ps1` failed linking into `.blood/` when `.blood/` did not yet exist. | Ensured `.blood/` is created before `clang` link in both scripts. | `scripts/one-login.ps1`, `scripts/test-desktop.ps1` |

---

## 2. Verification Matrix (All Automated Suites Passing)

| Suite / Check | Result | Key Observed Evidence |
|---|---|---|
| `blood check` (`blood 0.0.25`) | **PASS** | `ok: check` across all 11 workspace packages |
| `blood test` (`blood 0.0.25`) | **PASS** | **`42/42` passed**, `0` failed, `0` skipped, `0` refused (incl. `zrq_find` and `zrq_gov` property tests) |
| `scripts/test-desktop.ps1` (`pass2-candidate`) | **PASS** | Isolated registry stage + exact & profile-wide Undo + `WinBlood-Recover-Explorer.cmd` (deletes WinBlood shell, refuses `existing.exe`) + `test-login.c` hung-bar timeout (`0xDEAD0001`) + `%VAR%` shortcut launch + 6/6 coding-agent dry-run audit + guardian loss / 4-failure recovery + private clipboard + cross-process notification queue + 3-monitor 300%-DPI checks; original Explorer & live Winlogon unchanged |
| **Real 3-monitor / 300%-DPI TV assertions** | **PASS** | `Mon 0 (0,0) 96 DPI`, `Mon 1 (-2560,0) 96 DPI`, `Mon 2 (-1959,-2160) 3840×2160 @ 288 DPI (300% TV)`: **Files gap 0 px**, **Task Manager gap 0 px**, **Start `432×568` / `432×568` / `1296×1704`** (exact 3×), **Search `820×600` / `820×600` / `3824×2000` @ 288 DPI** (edit box inside client rect on all 3 displays) |
| **Coding-agent Start Menu dry-run audit** | **PASS (6/6)** | All 6 installed shortcuts resolved to direct desktop-local `CreateProcessW` with verified target binaries (no live apps launched): `Antigravity`, `DeepSeek Harness`, `OpenCode`, `Thoth Terminal`, `Codex CLI`, `OpenCode CLI` |
| `scripts/test-files-transfer.ps1` | **PASS** | Selection, sorting, filtering, group shell objects, Unicode OLE copy, recycle, safe undo/redo, collision checks |
| `scripts/test-archive.ps1` (`pass2-candidate/wb-files.exe`) | **PASS** | Unicode, 65 MiB, empty directory, collision, and locked-member ZIP checks |
| `scripts/test-search-review.ps1` | **PASS** | Constraints, alphabetical pages, pre-ranking exclusions, 5 MiB tail, split Unicode, UTF-16 |
| `scripts/audit_theme_roles.py` | **PASS** | 10 presets, 530 contrast checks; semantic folder icons min dark 5.00:1, light 4.12:1 |
| Native C unit tests (`test-tm-model`, `test-theme-roles`, `test-theme-contrast`, `test-disk-scan`, `test-disk-layout`, `test-telemetry`, `test-providers`) | **PASS (7/7)** | Identity/PID-reuse lock, responsive headers, contrast tokens, disk scan/cancel, treemap layout, O(1) append flight log, independent ETW provider retry |

### Blood `v0.0.26` Compatibility Note
Tested `blood 0.0.26 (#2be6ca2d)` (`F:\blood26-tool\bin`) against this workspace: **10 of 11 packages pass `blood check` immediately**. Only `zrq_gov/gov.blood` (`zrq_gov.main`) is rejected with `service_wiring` because Blood `v0.0.26` now prohibits a package that is imported as a `Dep` (`zrq_gov_tray` depends on `zrq_gov`) from `provide`-ing an `extern service` inside its own `main()`. Keeping `zrq_gov` intact avoids package-boundary churn during QC Pass-2; migrating the workspace to Blood `v0.0.26` later only requires extracting `zrq_gov`'s shared library into a `zrq_gov_core` member (or using Blood `v0.0.26`'s new built-in `windows: Windows { icon, product, ... }` manifest metadata to eliminate `Resources.ps1` stamping).

---

## 3. Matched Desktop Performance (ZeroRequiem: 8 Logical CPUs, 3 Monitors incl. 4K TV @ 300% DPI)

Measured on the same machine via `scripts/bench-desktop.c` (isolated private desktop `WinBloodShellTest_<pid>`, kill-on-close Job Object, production init path, 3-run median cold window-ready latency, 5.0 s settled idle window) vs live Windows native shell components over a matched 5.0 s settled window:

| Component | Cold Ready (median) | Private Commit | Working Set | Handles | Threads | Settled CPU (5 s) |
|---|---:|---:|---:|---:|---:|---:|
| **`wb-bar` (3-mon shell + tray + Start + desktop)** | 741.7 ms | **23.41 MiB** | **45.48 MiB** | 482 | 10 | **0.0 ms (0.000%)** |
| **`wb-files` (File Explorer)** | **62.5 ms** | **10.92 MiB** | **31.02 MiB** | 423 | 12 | **0.0 ms (0.000%)** |
| **`wb-disk` (Disk Analyzer, settled)** | **31.0 ms** | **8.18 MiB** | **27.20 MiB** | 357 | 11 | **0.0 ms (0.000%)** |
| **`wb-setup --personalize`** | **31.1 ms** | **7.53 MiB** | **27.77 MiB** | 374 | 11 | **0.0 ms (0.000%)** |
| **`zrq-ui` (Instant Search popup, settled)** | **30.8 ms** | **16.45 MiB** | **44.27 MiB** | 558 | 12 | **0.0 ms (0.000%)** |
| **`zrq-gov-tray` (TM visible @ 1000 ms)** | 485.8 ms | **40.77 MiB** | **65.67 MiB** | 591 | 15 | **171.9 ms (0.429%)** |
| **`zrq-gov-tray` (TM hidden @ 2000 ms)** | n/a | **34.51 MiB** | **41.12 MiB** | 259 | 6 | **31.2 ms (0.078%)** |
| *Windows `explorer.exe` (live)* | *(running)* | 745.83 MiB | 284.93 MiB | 6,039 | 153 | 0.0 ms (0.000%) |
| *Windows `StartMenuExperienceHost` + `ShellExperienceHost` (live)* | *(running)* | 189.57 MiB | 250.72 MiB | 2,119 | 56 | 0.0 ms (0.000%) |
| *Windows `SearchHost.exe` (live)* | *(running)* | 91.86 MiB | 139.37 MiB | 1,155 | 23 | 0.0 ms (0.000%) |
| *Windows `SearchIndexer.exe` (live)* | *(running)* | 68.72 MiB | 62.43 MiB | 2,125 | 16 | 0.0 ms (0.000%) |
| *Windows `Taskmgr.exe` (prior matched A/B on ZeroRequiem, not running now)* | *(prior)* | ~241 MiB | ~444 MiB (summed) | — | — | ~2.0% visible |
| *Upstream WinRust reference (`2f8823a`, published upstream — not run live here)* | *(reference)* | ~15–40 MiB class | ~30–60 MiB class | — | — | event-driven ~0% idle |

**Key Takeaways:**
- Full 3-monitor WinBlood shell (`wb-bar`: `23.41 MiB` Private Commit / `45.48 MiB` WS / `482` handles / `10` threads / `0.000%` idle CPU) uses **40.0× less Private Commit** and **11.8× less Working Set** than the combined live Windows shell stack (`explorer + StartMenuExperienceHost + ShellExperienceHost` = `935.40 MiB` Private Commit / `535.65 MiB` WS / `8,158` handles / `209` threads).
- `wb-files`, `wb-disk`, `wb-setup --personalize`, and `zrq-ui` all reach visible window-ready in **31–63 ms** and settle to **0.000% idle CPU**.
- `zrq-gov-tray` runs visible at `1000 ms` refresh with **`40.77 MiB` Private Commit / `0.429%` CPU** (~5.9× less Private Commit and ~4.7× lower CPU than prior matched `Taskmgr.exe`), and drops to **`0.078%` CPU** hidden with 2-second flight recording.
- Note: live `zrq-find-svc` running on the host (`918.07 MiB` Private Commit) is the untouched older installed service; the staged `zrq-find-svc.exe` v2 candidate was not installed live during this unattended pass.

---

## 4. What Could Not Be Verified Without Sign-In / Interactive Switch / VM

- Real Windows `Winlogon` sign-in shell handoff (requires actual sign-out/sign-in or disposable Windows VM).
- Interactive `SwitchDesktop` visual inspection (`scripts/test-switch.c --switch-and-return` / `--test-toggle`) — deliberately skipped while unattended so active session focus is never disturbed.
- Live packaged UWP/MSIX app activation across `WinBloodTrial` vs `Default` desktops under a real WinBlood logon.
- Live power commands (Lock, Sign out, Restart, Shutdown) and live monitor hot-plug / sleep-resume transitions.
- Live installation or service cutover (explicitly withheld until user review).

---

## 5. Staged Candidate & Reversible Trial / Emergency Recovery Instructions

**Candidate directory:** `F:\WinBlood-neon-pass2\artifacts\pass2-candidate\` (hashes in `SHA256SUMS.txt`).

### Option A — Zero-Risk Standalone App Preview (No Shell Changes)
Launch any staged app directly from `F:\WinBlood-neon-pass2\artifacts\pass2-candidate\`:
```powershell
& F:\WinBlood-neon-pass2\artifacts\pass2-candidate\wb-files.exe
& F:\WinBlood-neon-pass2\artifacts\pass2-candidate\wb-disk.exe
& F:\WinBlood-neon-pass2\artifacts\pass2-candidate\wb-setup.exe --personalize
& F:\WinBlood-neon-pass2\artifacts\pass2-candidate\zrq-ui.exe --preview
& F:\WinBlood-neon-pass2\artifacts\pass2-candidate\zrq-gov-tray.exe --show --no-tray --instance preview
```

### Option B — Reversible Separate-Desktop Trial (Explorer Stays Intact on `Default`)
1. Run `F:\WinBlood-neon-pass2\artifacts\pass2-candidate\wb-bar.exe --desktop` (or `--switcher`).
2. Press **`Ctrl+Alt+Backspace`** at any time to return immediately to your unchanged Windows desktop.
3. Emergency fallback from anywhere: `Ctrl+Shift+Esc` → Task Manager → File → Run new task → `explorer.exe` (or run `wb-login.exe --restore-explorer`).

### Option C — One-Login Primary Shell Trial (Single Sign-In Only, Auto-Reverts)
1. Stage once (writes per-user `HKCU\...\Winlogon\Shell` only, stages `%USERPROFILE%\WinBlood-Recover-Explorer.cmd`, refuses if a custom shell already exists):
   ```powershell
   pwsh -NoProfile -File F:\WinBlood-neon-pass2\scripts\one-login.ps1 -Action Stage -Payload F:\WinBlood-neon-pass2\artifacts\pass2-candidate
   ```
2. Sign out and sign back in: `wb-login.exe` immediately clears the `Shell` override before launching `wb-bar.exe`, monitors `wb-bar.exe` for startup (25 s) or runtime (12 s) hangs, and restores `explorer.exe` automatically on exit or hang.
3. **Undo before signing out (no `-Payload` needed):**
   ```powershell
   pwsh -NoProfile -File F:\WinBlood-neon-pass2\scripts\one-login.ps1 -Action Undo
   ```
4. **Zero-dependency emergency recovery (if `wb-login.exe` never starts or `wb-bar.exe` hangs):**
   Press `Ctrl+Shift+Esc` → Task Manager → **File → Run new task** → run:
   ```text
   %USERPROFILE%\WinBlood-Recover-Explorer.cmd
   ```
   (Removes any WinBlood `--sign-in-once` Winlogon override while refusing foreign shells, and launches `explorer.exe` if not running — requires zero PowerShell, Blood, or WinBlood binaries.)
