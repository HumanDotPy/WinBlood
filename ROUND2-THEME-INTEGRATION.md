# Round-2 theme integration — Astra handoff

**Branch:** `qc-first-pass` (worktree `F:/WinBlood/.agents/worktrees/qc-first-pass`)  
**Base:** `9e20cf2` on the QA first-pass branch  
**Status:** committed locally on `qc-first-pass`; **not merged to `main`, not installed, no live settings changed**. The theme R&D worktree `F:/WinBlood-theme-rd` was used only as the approved input and generation workspace.

## What is integrated

- **Ten approved explicit-role presets** in generated `wb_core/theme_round2.blood`: Crimson Carbon, Royal Amethyst, Gamma Blue, Emerald Circuit and Solar Amber, each dark and light. The generator is `F:/WinBlood-theme-rd/theme-rd/tools/export_winblood_theme_round2.py`; do not hand-edit the generated file.
- **Crimson Carbon dark is the default look.** `preset_theme("Blood")` is the canonical Crimson Carbon dark solution with its name kept as `Blood`; fresh installs and missing/malformed theme files resolve to it. The default look is the approved round-1 blind preview **B**.
- **Explicit semantic roles replace per-app color guessing for round-2 presets.** `ThemeTokens` carries the 28 solved roles (canvas, surface, panel, raised, gradient endpoints, subtle/control borders, text/muted/disabled, accent fill/hover/pressed/ink/on-accent, selection/rail, focus/link, status foreground/background pairs) plus the three approved radii `(control 8, panel 10, window 12)`. `wb_core.role_values` emits them in the R&D order and `wb_native_theme_roles` applies them directly to `WBPalette`.
- **Legacy compatibility is explicit.** The five previous looks (Mint/Requiem Dark, Light/Requiem Light, Terminal, Ruby, Classic) and old theme files keep the legacy palette derivation path (`role_tokens=false`).
- **Custom and Windows accents are contrast-aware.** On the explicit path a custom RGB accent or the current Windows accent is adjusted toward white in dark mode/black in light mode until its fill is at least 3:1 against the panel, surface and canvas and its selection tint, and it has a readable on-accent label (best of black/white, >=4.5:1). Hover/pressed stay on the same hue and retain label contrast; accent ink/focus is solved against all surface roles and the selection. Preset accents are used exactly as approved. Amethyst and Gamma therefore remain independently purple and blue rather than becoming pastel Crimson derivatives.
- **Personalization was rebuilt around the new model** (`wb_setup/setup.blood`, `wb_setup/c/setup_win32.c`): five family buttons, Follow Windows / Dark / Light, Preset accent / Windows accent / Custom color… / Rounded, five classic looks, and the existing desktop-bar edge/centering/height/opacity/auto-hide/glass controls. It previews the same tokens all apps consume; Save writes `%LOCALAPPDATA%\WinBlood\theme.json` atomically and Cancel discards. The dialog is 696x698 and uses role-aware fills, borders, gradients, selection and focus paint.
- **Shared shell/material usage across painters.** Bar, desktop rail, Files/Photos, Search, Task Manager, Disk, Setup and Personalization use gradient surface/panel endpoints where appropriate, `border_control` for interactive edges, `border_subtle` for low-emphasis separators, `raised` for active tabs, `selection_rail` for active/selected indicators, `focus_ring` for input focus, `text_disabled` for disabled glyphs and the active `ok`/`warn`/`error` roles for Task Manager's fallback tray icons (ring now derives from `wb.panel`).
- **QA fixes preserved:** Task Manager selection identity/safety (`tm_model.c` untouched), async Disk scan/progress/cancel worker logic (only tile border role changed), plain branding, and semantic folder icons. Files' six folder colours are unchanged semantically with darker light-mode variants (see contrast audit below).
- **Migration:** an old `theme.json` without round-2 fields decodes using the new field defaults. Old default/QA-graphite neutral `Blood` files are upgraded in memory to canonical Crimson Carbon dark while preserving follow mode, bar edge/height/opacity/centering/auto-hide, glass, corner-radius choice, alternate look names and custom/system accent selections. Custom neutral fields are left on the legacy path; legacy non-Blood looks are unchanged. The migration never rewrites a file merely by loading it.

## Verification completed

All commands were run in `F:/WinBlood/.agents/worktrees/qc-first-pass`.

| Check | Result |
|---|---|
| `blood check` | `ok: check` |
| `blood test` | **42 passed, 0 failed, 0 refused** (includes all ten preset contrast contracts, default-B identity, family/mode helper preservation, old JSON decode/migration, and independent purple/blue anchors) |
| `scripts/test-theme-roles.c` (compiled with clang, run as `.blood/test-theme-roles.exe`) | **PASS** — explicit dark/light roles; 8 raw custom accents x both polarities; fill/on-accent/ink/focus/rail boundary checks; read-only Windows accent path |
| `scripts/test-theme-contrast.c` | **PASS** — legacy palette contrast and Ruby/Classic compatibility |
| `scripts/audit_theme_roles.py` | **PASS** — parses the actual generated Blood presets: **10 presets, 530 contrast checks**. Semantic folder icons: 6 dark + 6 light colours, minimum contrast across all presets **5.00:1 dark, 4.12:1 light** (target >=3.0) |
| `scripts/test-tm-model.c` | **PASS** — selection identity and responsive headers (1060..1600 px) |
| `scripts/test-disk-scan.c` | **PASS** |
| `blood build <app>.main` | **9/9 built** into ignored `artifacts/round2-staging/`: `wb-setup.exe`, `wb-bar.exe`, `wb-disk.exe`, `wb-files.exe`, `zrq-find.exe`, `zrq-ui.exe`, `zrq-gov.exe`, `zrq-gov-tray.exe`, `zrq-find-svc.exe` |

### Native launch smoke (final binaries, isolated `LOCALAPPDATA`)

Two throwaway profiles were used: `artifacts/round2-staging/preview-profile` (no theme file, so default Crimson Carbon dark) and `artifacts/round2-staging/stage-amethyst-light` (saved Amethyst Light `theme.json`). Each process was closed after observing its window; no staged process was left running.

| Staged binary / arguments | Default profile | Amethyst Light profile |
|---|---|---|
| `wb-files.exe --preview` | window title `Files`, responding | `Files`, responding |
| `wb-disk.exe --preview` | `Disk`, responding | `Disk`, responding |
| `wb-setup.exe --personalize` | `WinBlood Personalization`, responding | `WinBlood Personalization`, responding |
| `zrq-gov-tray.exe --show --no-tray --instance Round2Final` | `Task Manager`, responding | `Task Manager`, responding |

`wb-bar.exe` was built but deliberately not launched, because its preview/trial path can alter the desktop or tray. `zrq-gov-tray` was launched with `--no-tray` so no notification icon was installed in the live profile. The live `C:/Users/WillR/AppData/Local/WinBlood/theme.json` SHA-256 was still `2C1C0457984B1CA399EC949F0AF82233FA21A4D9DAD1EC2BB67B29E5F822C906` after all checks; only the isolated staged profile contains a written theme file.

## Blocked / not verified

- **No native screenshots or click-through.** Computer Use `getCapabilities` reported an unlocked Windows session, but `getApp` on the staged `wb-setup.exe` returned `APP_ACCESS_TIMED_OUT` because the approval prompt timed out. Per the Computer Use rules that app was not retried and no alternate screen-capture or UI-automation bypass was used. Therefore the new Personalization layout, gradients, contrast in pixels, button hit targets, and all ten families are verified by source review, compile/build, model tests and window launch/title, **not by a captured image or manual CUA click**.
- **`zrq-ui.exe --show` exited immediately** in the staged smoke because the installed Search instance owns the single-instance mutex. The installed process was left untouched; Search's rebuilt binary was not exercised in a live window. Static role checks and compilation covered its painter.
- **Not runtime-tested here:** live Follow Windows switching with concurrent OS theme/accent changes; the Windows Choose Color dialog and its return path; Save error handling; per-monitor DPI scaling (100–200%), forced-colors/high-contrast mode, DWM titlebar/native caption rendering, animations, multi-monitor placement; the real bar overlay/desktop trial/glass toggle; `zrq-find-svc` service behavior; Photos viewer as a separate window; full MSI install/upgrade/rollback and runtime resource/icon stamping.
- **Not done by design:** no `main` merge, no installation, no service/permission/registry-default changes, no live-profile theme edits, no changes to the R&D worktree.

## Review map

- Theme contract/presets: `wb_core/theme.blood`, `wb_core/theme_round2.blood` (generated)
- Native palette/roles: `wb_native/c/theme.h`, `wb_native/c/theme.c`, `wb_native/theme.blood`
- Personalization: `wb_setup/setup.blood`, `wb_setup/c/setup_win32.c`
- App painters: `wb_files/c/files_win32.c`, `wb_files/c/photos.c`, `zrq_ui/c/popup_win32.c`, `zrq_gov_tray/c/tray_win32.c`, `wb_disk/c/disk_win32.c`, `wb_bar/c/bar_win32.c`, `wb_bar/c/desktop.c`
- Tests/audits: `scripts/test-theme-roles.c`, `scripts/audit_theme_roles.py` (plus existing contrast, Task Manager model and Disk scan tests)
- Earlier QA pass evidence: `QA-FIRST-PASS.md`
