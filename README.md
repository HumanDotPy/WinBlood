# WinBlood

[![Windows build](https://github.com/HumanDotPy/WinBlood/actions/workflows/nightly.yml/badge.svg)](https://github.com/HumanDotPy/WinBlood/actions/workflows/nightly.yml)

Native desktop utilities for Windows 10 x64 (build 19041 or newer) and Windows 11 x64 built with [Blood](https://github.com/anomalyco/blood) and Win32.

![WinBlood, Search, Task Manager, Files, Disk and Bar at Windows icon sizes](packaging/icons/preview.png)

**[Nightly builds](https://github.com/HumanDotPy/WinBlood/releases) are unsigned and experimental. Test in a disposable Windows VM.** No stable version has shipped.

- Search local apps, settings and indexed files. Ctrl+H includes hidden results until Search closes. No web search.
- Inspect resource use, process groups and Flight Recorder in Task Manager.
- Browse folders in tabs, inspect disk usage and try a desktop bar alongside Explorer. Bar clipboard history is off by default. Enable it from Clipboard for the current session.
- Personalization starts with the Blood palette. Choose Mint for the previous dark palette. Custom and Windows accents carry across presets. Bar is optional, starts at the bottom when explicitly launched and has no sign-in requirement.

## Desktop trial

**WinBlood Desktop Switcher** (`wb-bar.exe --switcher`) starts in the background on Windows. Press **Ctrl+Alt+Backspace** to switch to WinBlood. Press it again to return to Windows. The host and open windows stay alive. The shortcut is reserved for the current session only. Launch **Return to Windows** (`wb-bar.exe --return`) to stop the switcher and release the shortcut. Start the switcher again after signing in if desired.

**WinBlood Desktop Trial** (`wb-bar.exe --desktop`) opens a separate Windows desktop with a bottom taskbar on each display. Explorer stays on the original desktop. Each taskbar meets the physical monitor edge and covers at least the bottom work-area reservation. The shell adjusts maximized frames in both directions and compensates for invisible sizing borders when snapping. It leaves the system work area unchanged. Neither the trial nor the older optional Bar changes sign-in. The [parity matrix](PARITY.md) lists open gaps and validation requirements.

In the standalone trial, **Ctrl+Alt+Backspace** exits the trial. You can also select Return to Windows in Start, use the gear menu, or run `wb-bar.exe --return` from another process in the same Windows session. If the guardian has exited while the trial is active, run `wb-bar.exe --return` again after unlocking to return directly from WinBloodTrial. If both Bar processes fail, run the separate recovery program **wb-login.exe --restore-explorer** from Windows Task Manager’s Run new task. It switches from WinBloodTrial to Default independently and leaves a responsive Explorer alone. It refuses unrelated input desktops. The guardian requires the return chord and a responsive host before switching. If startup fails, Windows remains active. It retries a failed host up to three times.

Save work and close trial apps before leaving. The trial does not terminate user apps. Reopen the trial to reach apps that remain on that desktop. The two desktops share a user account, files, settings and clipboard. Some single-instance apps, Windows Settings pages and packaged apps may activate on the original desktop. Use a disposable VM for logon and recovery testing.

| Keys | Trial action |
|---|---|
| Ctrl+Esc or Ctrl+Alt+Space | Open Start. Type words, use arrows or Page Up/Down and press Enter. Right-click an app or press Ctrl+P to pin or unpin. The first pins also appear on each taskbar as space permits. |
| Ctrl+Alt+E / F / M / I | Files / Search / Task Manager / Personalization |
| Ctrl+Alt+Left / Right | Snap the active window to half the display |
| Ctrl+Alt+Up / Down / N | Fill the available area / minimize / move to the next display |
| Ctrl+Alt+T / D | Tile windows on the pointer's display / show or restore the desktop |
| Ctrl+R in Start | Open the 20 most recent Windows document shortcuts. Ctrl+Home and Ctrl+End jump to the first and last result. |
| Ctrl+Alt+B | Open tray applications. Right-click the taskbar chevron to pick an app for its context menu. |
| Ctrl+Alt+W | Choose a window across all displays, including minimized apps. |
| Ctrl+Alt+V | Open text history, enable it for this trial, pin a copy or copy it back to the clipboard. |
| Ctrl+Alt+Backspace | Switch in either direction with Desktop Switcher, or exit a standalone trial. |

WinBlood scrolls one row per wheel notch in Start, Files, Search, Task Manager and Disk. Small wheel deltas accumulate until they reach a notch. Photos uses a 1.10× zoom step. Windows settings are unchanged.

Click a desktop icon and use the arrow keys, Enter or Alt+Enter. Drag a shortcut onto a free cell on any display or swap two items. This changes the WinBlood layout only. Right-click for Open and Properties. F5 refreshes the desktop. A borderless fullscreen app can cover its monitor’s bar. Resizable maximized windows are fitted above the bar without changing Windows’ global work area.

The gear menu controls master volume, default playback and recording devices for all roles, per-session app volume across active outputs, and microphone level and mute on the default multimedia input. Under App volumes, choose a session and use Output for this app to change its playback device or follow the Windows default again. Windows can retain this preference after the app restarts. Audio and display changes apply across desktops. Quiet mode suppresses WinBlood notification banners for this session. The latest eight tray messages remain in Notifications until cleared or the host exits. Click a banner to activate its app, or use the close button to dismiss it.

Search Start for Lock this PC, Sign out, Restart this PC or Shut down. Each opens a confirmation menu. These actions affect the entire Windows session. To leave just WinBlood, choose Return to Windows.

Clipboard history starts off. When enabled it keeps up to 16 recent text copies and eight pins in memory. Only items with an owner on the trial desktop are eligible. Large items and items marked for exclusion or special history or cloud handling are skipped. Apps can copy sensitive text without those markers. Choose Stop and clear text history before copying secrets. Leaving the trial clears the list. The Windows clipboard itself remains shared.

Shortcuts other than Return are best effort. The gear includes native audio controls and Display mode. Power, Wi-Fi, Bluetooth, Network and Sound open Windows Settings, which may appear on the original desktop. Display mode offers a temporary resolution and refresh change. Choose Keep changes within 15 seconds to save it. Test these system-wide changes on a disposable PC. Choose Reload theme and apps after changing the palette or installing new shortcuts. Right-click a task to move or close it. Click the clock to open the calendar.

## Primary shell testing

`wb-bar.exe --shell` hosts the inherited Default desktop and refuses an existing Explorer shell or taskbar. The guardian restarts a failing host up to three times. Return, guardian loss or exhaustion of those retries requests Explorer on the same desktop. This mode leaves the sign-in configuration alone.

In primary mode, Start loads registered apps from the current user's AppsFolder in the background. Packaged launch requests run in a separate helper. It looks for a visible window on this desktop, including a hosted application frame with a child owned by the activated process. If activation fails or the window never appears, Start offers recovery. Choose **No** to keep WinBlood running. Some UWP apps still require Windows shell services, so a successful activation alone does not establish compatibility.

**Experimental one-login test for a disposable profile only.** Save work and take a VM snapshot first. Use a stable local installation path. Do not update, move or remove the payload during the test. Run these commands in PowerShell 7 from the checkout. Substitute the installed folder.

```powershell
$bin = "$env:ProgramFiles\WinBlood"
./scripts/one-login.ps1 -Payload $bin -Action Check
./scripts/one-login.ps1 -Payload $bin -Action Stage
```

Stage runs the isolated tests and verifies the rescue script in your profile before setting the per-user Shell value. It refuses existing overrides. Sign out yourself, then sign in once. To cancel before signing out, use `./scripts/one-login.ps1 -Action Undo`.

**Recovery from a blank desktop**. Press Ctrl+Shift+Esc, choose Run new task and enter `%USERPROFILE%\WinBlood-Recover-Explorer.cmd` as the same user without elevation. The script can clear a pending WinBlood registration and start Explorer without WinBlood or PowerShell. If the script is missing, run `explorer.exe` and use Undo from the checkout. Check that the per-user Shell value is absent before another sign-out. If Task Manager is unavailable, restore the lab snapshot.

The native bootstrap deletes and flushes its exact registration before it launches the guardian. The guardian signals readiness only after its own desktop host responds. A missing first signal (25 seconds) or stalled heartbeat (12 seconds) triggers Explorer recovery. If Windows never starts the bootstrap, use the manual recovery route above.

Packaged applications that need Windows shell services can fail on Windows Home. On failure WinBlood offers to return to Explorer and retry. Declining leaves the trial running. This experimental flow does not configure permanent Shell Launcher or process all Windows startup apps.

## Everyday controls

- **Files** — Click a column to sort, then click again to reverse. Modified appears in wider windows. Ctrl-click to toggle rows, Shift-click or Shift+arrow to extend a selection, and Ctrl+A to select visible items. Sorting retains selected files. Filtering removes hidden rows from the group. Drag files into a folder or another window. Hold Ctrl to request a copy. Shift-right-click opens Windows shell actions. Press Delete to confirm recycling up to 1,024 selected local items at a time. Shift+Delete has the same behavior. Ctrl+Z and Ctrl+Y undo and redo recycle and rename actions in this Files window (32 groups). Undo uses the returned Recycle Bin item. Changed identities, timestamps, attributes, sizes or occupied destinations stop replay. Correct the conflict and retry to continue a partial group. Folder history checks the folder itself, not every descendant. Review folder contents before confirming redo. Reparse points and unsupported paths are refused. Closing Files drops its history, leaving recycled items in Windows. Paste, drag/drop, new folders, archives and Windows shell actions do not participate in this history. Use F2 to rename one item, Ctrl+C/X/V to copy, cut or paste and Alt+Enter for Properties. Ctrl+T or the plus button opens Home. Shift-click the plus button to open the current folder in a new tab. Ctrl+Tab cycles tabs. Ctrl+Shift+T restores a closed folder. Disk usage opens a map of the active folder. The sidebar follows Windows known folder locations and opens the Windows Recycle Bin. Right-click a folder for Create ZIP archive. The built-in ZIP32 writer stores files without compression, refuses existing destinations, and stops on links, unreadable items and ZIP64 sizes.
- **Photos** — Open WinBlood Photos or right-click a supported image in Files. Use the arrows to browse, O to open, the wheel to zoom, drag to pan, 0 to fit, 1 for original size, R to rotate and F11 for full screen. Changes affect only the view.
- **Disk** — The map shows up to 36 of the largest entries. The list ranks up to 128. Percentages use the total across scanned entries. Reparse points, inaccessible paths and folders deeper than 16 levels are skipped. The window opens immediately; scanning runs on a background thread with live folder/file progress and a Cancel scan control. Press F5 to rescan or Backspace to go up.
- **Search** — Use `text:needle *.rs` for a bounded text scan of up to 256 candidates, 8 MiB per file and a 2.5-second budget checked between reads. UTF-8 and BOM-marked UTF-16 are supported. Content matching uses case-insensitive Windows ordinal comparison. The result list is partial. Use up to eight terms of 127 UTF-8 bytes each and eight comma-separated extensions of up to 23 bytes each. To hide file and folder results, create `%LOCALAPPDATA%\WinBlood\search-exclude.txt` in UTF-8 with one drive, path or folder name per line. Examples include `W:`, `D:\Builds` and `node_modules`. The next query picks up changes. Use up to 256 rules in a file of at most 32 KiB. Matching ignores case and respects path boundaries. Exclusions apply even with Include hidden. Search sends exclusion rules to the local service for each file query. Matching entries are filtered before ranking. The index is unchanged. This display filter does not restrict file access.

## Installing a nightly

Download the x64 MSI and its SHA-256 sidecar from the same release. Compare the result of **Get-FileHash** against the published checksum. A checksum verifies file integrity. The nightly has no publisher signature.

The installer adds Start menu shortcuts and an automatic Local System indexing service, ZrqFindSvc, configured for the installing account. Setup blocks existing unmanaged installations. Leave them in place and use a clean VM. Explorer, Windows Search and the sign-in shell remain unchanged.

The optional update feature checks GitHub Releases while a WinBlood app is running, at most every six hours for nightly users. Checks send no search terms. You can also use **Check for WinBlood updates** in Start. Updates require manual installation. Use Windows Installed apps to change or remove WinBlood. Personal settings remain.

## Building

Use PowerShell 7 on Windows x64 with Blood 0.0.30, LLVM 21.1.8, the Windows SDK, Visual Studio C++ tools and .NET SDK. The [workflow](.github/workflows/nightly.yml) pins tool downloads and checks the assembled installer.

~~~powershell
dotnet tool install wix --tool-path .blood/wix --version 4.0.6
.blood/wix/wix.exe extension add WixToolset.UI.wixext/4.0.6
blood test
blood check
./scripts/build-winblood-msi.ps1
~~~

Local builds go to **artifacts/** and have no release feed. The public nightly channel uses a separate build flag. Wallpaper and Arcade are separate projects.

## Release process

A push to main or a pull request builds the public workspace. On main, the hosted Windows runner exercises installation, service ownership, repair and uninstall. At 07:23 UTC each day, the [nightly workflow](https://github.com/HumanDotPy/WinBlood/actions/workflows/nightly.yml) checks for an untagged main revision. Use **Run workflow** on main to publish on demand. If main advances during a build, dispatch the current revision or wait for the next scheduled run.

Nightlies use **0.3.N**, where N is the workflow run number. Skipped numbers are expected. Only a successful main-branch manual or scheduled build passes its MSI and checksum to the release job. That job has the release permission and publishes a GitHub prerelease tagged **nightly-v0.3.N**. A rerun must never replace a published tag. Dispatch a new run for a new version.

### Stable releases

Stable builds are a separate manual operation on a trusted Windows signing host. Never put signing material in a pull request, build log, repository or public runner. Before promoting a release, review the revision, test rollback and upgrades in a VM, validate notices and verify service removal. Choose a higher three-field MSI version than every previous release on either channel. Advance the nightly version series before it next ships.

~~~powershell
# Run from a clean checkout of the reviewed main revision.
$version = Read-Host 'New stable version'
$thumbprint = Read-Host 'Code-signing certificate thumbprint'
./scripts/build-winblood-msi.ps1 -Release -Channel Stable -Version $version -Certificate $thumbprint
$msi = "artifacts/WinBlood-$version-Stable-release/WinBlood-$version-Stable-x64.msi"
if ((Get-AuthenticodeSignature $msi).Status -ne 'Valid') { throw 'Missing publisher signature' }
gh release create "v$version" $msi "$msi.sha256" --repo HumanDotPy/WinBlood --target (git rev-parse HEAD) --title "WinBlood $version" --draft --generate-notes
~~~

Review the draft and verify both assets before making it the latest stable release. Stable checks use GitHub's latest release. Nightly checks inspect prereleases. Link a website download to the published asset or mirror its exact bytes and SHA-256 file.
