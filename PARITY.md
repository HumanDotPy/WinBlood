# WinBlood desktop parity

Reference baseline [WinRust 0.9.0](https://github.com/HuhDept/WinRust/releases/tag/v0.9.0) and [upstream feature list at 1ef3968](https://github.com/HuhDept/WinRust/blob/1ef3968c0bafcba6565ed558c3c7aa7bc680f302/README.md). Compare behavior, including recovery, before declaring a feature complete. A handoff opens an existing Windows or third-party surface. It does not count as a native replacement.

## Shell readiness

| Area | Working path | Remaining acceptance work |
|---|---|---|
| Desktop ownership | Separate Win32 desktop with per-monitor backgrounds and independent taskbars. Explorer remains on Default. | Verify a fresh shell logon in a disposable interactive VM. Exercise secure desktop transitions, sign out, workstation lock, accessibility, IME and remote sessions. No logon takeover in this build. |
| Recovery | Guardian waits for readiness, detects a frozen UI thread, returns on exit, and retries failed hosts up to three times. Existing windows can be reached again by re-entering the same trial. | Test real input switches, guardian loss, updates during use and recovery after reboot. Validate that every user document can be recovered. |
| Desktop items | User and public desktop files, folder launch in Files, shell open, watch for additions and removals. | Drag, keyboard selection, arbitrary placement, per-display placement, native properties and context menus, folders as fences, saved positions, file drops, wallpaper and slideshow per display. |
| Start | Apps and settings search by words in any order, Programs shortcuts, keyboard paging and persistent pins. | Packaged app activation on the correct desktop, recent documents, app groups, letter jumps, reorder by dragging, power and session controls. |
| Taskbar | Bottom bar per screen with grouped task buttons, overflow, minimize, focus, maximize, close and show desktop. The legacy overlay is separate. | Reorder apps, jump lists, thumbnail previews, pin-to-bar, drag targets, attention and progress, full-screen rules, touch keyboard and per-monitor hide/edge settings. |
| Notification area | Native Win32 notification icon add, change, remove and version negotiation, click routing and recent notices on the private desktop. Task Manager re-registers after shell creation. | Test more applications, older payloads, overflow preferences, icon positioning queries, balloon events, notification center, toast actions and quiet hours. |
| Window management | Tile current monitor, keyboard snap halves, move between monitors, restore minimized tasks. | Native work-area reservation for unconstrained maximize, drag preview, all snap zones, keyboard focus switching, virtual desktops, layout persistence, fast game and remote-client switching. |
| Displays | Enumerate physical bounds including negative origins, scale each bar and Start, refresh topology on display changes. | Hot-plug, sleep, DPI moves, rotations, primary swaps and multi-adapter hardware validation. |
| Clock and controls | Calendar, memory and battery status, native master volume and mute, system volume mixer, network, sound, Bluetooth and power handoffs. | Native audio device, per-app and microphone controls, Wi-Fi and Bluetooth operations, HDR, calendar reminders and weather. |
| Clipboard and capture | Optional trial text history with session pins, copy-back, owner desktop checks and sensitive format exclusions. | Validate clipboard managers, image and file history, and private-item handling across third-party apps. Screenshot markup, video capture, microphone and pause. |
| Customization | Blood red, Mint and four other looks. Shared palette, Windows mode, custom accent, reload from trial. | Live updates in all open windows, shortcut editor, full localization, accessibility, terminal profiles, wallpaper picker, widgets, media controls and extension lifecycle. |

## Applications and maintenance

| Area | Working path | Remaining acceptance work |
|---|---|---|
| Search and Run | Local NTFS and ReFS service, apps, settings, calculator, command launch, history, hidden toggle, content and extension filters, path exclusions. | Verify all hard links, PDF and Office contents, scoped content cache, IME, folder completion, elevated Run and global redirects. Keep hidden-session history private. |
| Files | Tabs, history, known folders, Recycle Bin handoff, filtering, sorting, rename, shell copy/cut/paste, Properties, terminal, Git, Disk. Background ZIP32 creation with collision and read error checks, CLI hash tools. | Multi-selection, drag/drop, checked undo/redo, delete with recycle confirmation, thumbnail workers, WSL, phones, network, BitLocker, favorites, folder colors, batch rename UI, compressed ZIP, ZIP64 and extraction, progress, show-in-folder, default folder handler. |
| Task Manager | Processes, resource graphs, services, Run and RunOnce keys, startup folders, automatic services, diagnostics, Flight Recorder and tray alerts. | Startup tasks, service startup and boot impact, Store apps, hybrid-core views, column reorder, process policies and reversible performance tuning. |
| Disk | Ranked treemap, folder navigation, read-only cleanup scan and quarantine model. | Deep and protected path accounting, asynchronous progress, review and verified quarantine transaction, cross-volume restore and expiry. Do not expose unattended deletion. |
| Settings | Personalization and links for devices, power, storage, display, apps, notifications, updates, network and accessibility. | Native readback, apply and rollback for each setting, DNS, audio routing, Bluetooth transfer, context menu management and per-app settings. |
| Tools | Photos with folder navigation, zoom, pan, rotate, EXIF orientation and GIF frame playback. Search arithmetic plus system handoffs for editor, calculator, management consoles and registry. | Check image metadata and animated GIF timing, photo copy and wallpaper. Native text editor, calculator with history and conversions, player, event viewer, registry, device and partition management. |
| Ecosystem | Existing standalone Wallpaper and Arcade remain separate. | Per-display live wallpapers, media integration, extensions, permissions and mod catalog. |
| Installer and updates | MSI, trial and return entries, opt-in updates, repair and removal tests. | Component selection, signed release and rollback, ongoing-session coordination, shell registration backup and post-reboot verification. |
| System modifications | No automatic service suppression, app removal or security changes. | Reversible policy controls require reviewed undo data. Irreversible image purging is outside the trial. |

## Regression checks

Run `blood test`, `blood check`, `blood lint` and the MSI build. Run `./scripts/test-desktop.ps1 -Payload <payload-folder>` and `./scripts/test-archive.ps1 -Exe <path-to-wb-files.exe>`. The isolated tests do not switch the interactive desktop. They cover monitor geometry, Start search, task enumeration, snapping, tray messages, synthetic clipboard text, hang and crash recovery and the retry limit. The external driver launches real companion windows in a disposable process job. These checks cannot establish that sign-in replacement is safe.
