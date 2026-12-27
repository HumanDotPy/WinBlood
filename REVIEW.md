# WinBlood review and Skydive handoff

Rechecked the 36 findings from the December 26 review against WinBlood 67bf409 and [WinRust c0e43e7](https://github.com/HuhDept/WinRust/tree/c0e43e7e3265e25e5a0f1e798599c0c5d8b65306). The matrix also covers the subsequent 14 upstream commits through 2f8823a. See [PARITY.md](PARITY.md) for broader roadmap items. Fixed means the reported code path changed or the claim was disproved. Partial means known behavior remains. Hardware and sign-in approval are separate.

| ID | Status | Evidence and limits |
|---|---|---|
| H01 | Fixed | Files rows, gallery listing, filters and Disk tiles accommodate NTFS Unicode components. test-review covers 230 CJK and 130 Cyrillic characters. Fixed-size batch outputs still have total byte limits. |
| H02 | Partial | Complete child paths get drive or UNC prefixes for Files operations, Photos and Disk traversal. Service query paths and Search rows allow 4095 UTF-8 bytes. Files navigation caps at 1023 UTF-16 units, Disk recursion at 16 levels. Association handlers, index fallbacks and legacy APIs have their own limits. |
| H03 | Partial | Display mode in Start and gear reads attached displays and filtered modes. Driver test, temporary apply, readback, 15-second revert and explicit save are implemented. Read-only probe and simulated driver, cancellation and confirmation tested. Verify live changes, topology, primary, scale and HDR separately. |
| H04 | Fixed | Start and Search check launch failure and warn on private-desktop Windows Settings handoffs. Windows still controls activation location. |
| H05 | Fixed | Name and path comparisons run in worker and merge ordering before truncation, with full path tie-break. Two pages tested on 240 matches. |
| H06 | Fixed | Hidden first sizing uses target DPI and work area. Files and Task Manager cap layout scale on small work areas. Geometry fixture covers 96–192 DPI. Check mixed scaling and cramped columns visually. |
| H07 | Fixed | Tray command resolves sibling Search first, uses desktop-local preview off Default and reports launch failure. Private driver checks image path. |
| H08 | Fixed | GUID updates validate the registered owner and PID. Raw mouse events precede version 3/4 selection and context events. Keyboard overflow activation is distinct. Private fixture covers GUID, v3 and v4. Test third-party tray clients. |
| H09 | Fixed | Active playback and capture pickers, multimedia marker, all-role change with readback and best-effort restoration. Session volumes across outputs. App volumes includes a persistent per-app output and reset with role readback and rollback. Undocumented interfaces may be unavailable. Tested real readback and simulated writes only. |
| M01 | Partial | Return observes cancellation and a shared 30-second deadline. An explicit --return can recover an orphaned active trial without a guardian. Simulated secure input, cancellation, timeout and retry pass. Secure desktop remains untouched. Verify unlock after a timeout and automatic recovery on a disposable account before adoption. |
| M02 | Partial | Explicit app windows, frame windows, title fallback, window AppID and host exceptions. Verify packaged apps with no explicit window property and unusual app frames. |
| M03 | Fixed | Preserve order by window and PID across enumeration. Group anchor owns the button and active member supplies the title. |
| M04 | Partial | Hold for 450 ms, retain through owned dialogs and tool overlays, delay recheck on transient loss. Synthetic borderless test only. Check actual capture overlays and exclusive fullscreen. |
| M05 | Fixed | Path groups, WebView2 ancestry and separate service PIDs. Service names from SCM follow PID and creation time and refresh every 30 seconds while visible. Shared hosts report a combined total. |
| M06 | Fixed | Sort within foreground/background partitions for all 14 columns. Native model fixture checks both sections and totals. |
| M07 | Partial | Tray selects metric leaders and ancestors from the snapshot before serialization. Blood correlates observed metrics by PID and creation time. No process accusation on freeze or thermal alone. Correlation cannot prove causation. CLI snapshots and old logs can lack witnesses. |
| M08 | Fixed | Prefer WDDM utilization and most pressured adapter memory, fall back to available NVML fields. Unknown GPU blocks heavy work. Confirm on non-NVIDIA hardware. |
| M09 | Fixed | Suppress consumed frames, pause gaps and paused samples. Classify with the longer of tray and configured cadence. |
| M10 | Fixed | Provider mask survives helper transfer. Missing process columns display n/a and skip metric comparisons. Transient startup errors and missing providers retry after 30 seconds. Simulated busy network and denied disk providers recover without re-enabling the healthy provider. |
| M11 | Fixed | The v2 query carries local exclusion rules to the worker. Prospective winners are checked before insertion. UI filtering and bounded refill remain for hidden files and older services. Test includes 200 excluded hits ahead of a visible one. |
| M12 | Fixed | Visible partial status. Stream 64 KiB blocks with overlap, UTF-8 and BOM UTF-16, ordinal case matching and deadline checks between reads. Up to 8 MiB per file, 256 candidates and 2.5 seconds. Fixture covers a 5 MiB tail, UTF-16 and a Unicode match spanning blocks. |
| M13 | Fixed | Reject over-limit terms, extensions and content in Search and binary service. No less restrictive v1 retry. Parser test includes ninth term and oversized inputs. |
| M14 | Fixed | Left click checks painted row count and result bounds. |
| M15 | Fixed | Filtered inventories and flight history clamp at last page during paint. Performance ignores scroll. |
| M16 | Partial | Follow flag round-trips through look changes. Cached looks and accent refresh on Windows broadcasts. Test live edit brushes and cross-desktop theme propagation. |
| M17 | Fixed | CLI refuses collisions, rejects links, counts traversal, allocation and depth failures and exits nonzero on incomplete copy. No whole-tree rollback or protection against simultaneous malicious path substitution. |
| M18 | Fixed | Removed Verify files from installed UI and corrected claims. CLI verifies caller-supplied checksums only. Registry plans are models. No signed update or transaction executor. |
| M19 | Fixed | Hosted Windows job builds adjacent versions from the same source. Install previous, inject an MSI failure before commit, verify previous, upgrade, verify installed actions, repair and remove. [Hosted test passed](https://github.com/HumanDotPy/WinBlood/actions/runs/52047426945). A service-start fault and reboot still require separate testing. |
| M20 | Fixed | Append-only log handle and rename rotation. Native fixture measures process write bytes near 4 MiB. |
| M21 | Fixed | Process CPU denominator uses active CPUs across groups even if core sampling fails. On multi-group hosts the system graph folds per-processor PDH counters and rejects partial samples. Simulated two groups of 64 pass. Verify on >64-CPU hardware. |
| L01 | Fixed | Exclusive temp file, checked write, flush and close, write-through replace. Failed toggles revert with feedback. |
| L02 | Fixed | Folder-first comparison already preceded sort reversal. Added regression test. Empty listing is distinct from enumeration errors. |
| L03 | Fixed | Visible Search stays on its window monitor during preview reflow. Initial show follows pointer. |
| L04 | Fixed | README identifies Windows handoffs and cross-desktop behavior. |
| L05 | Fixed | README and MSI require x64 Windows build 19041 or newer. Synthetic launch checks include 9600, 18363, 19041 and 26100. Oldest build not boot-tested. |
| L06 | Partial | Model verifies copy and source, persists ledger first, refuses existing restore targets and retains payload on ledger failure. UI stays read-only. Atomic handle-based no-clobber, source-race and ledger failure tests still required. |

## Reproduce

From PowerShell 7 in the checkout with the README prerequisites installed, use an isolated test account. No switch or sign-in registration is needed.

```powershell
blood test
blood check
./scripts/build-winblood-msi.ps1
$p = 'artifacts/WinBlood-0.3.0-Nightly-local/payload'
./scripts/test-review.ps1 -Payload $p
./scripts/test-files-transfer.ps1
./scripts/test-archive.ps1 -Exe "$p/wb-files.exe"
./scripts/test-search-review.ps1
clang scripts/test-audio.c -o .blood/test-audio.exe -Xlinker user32.lib -Xlinker ole32.lib -Xlinker runtimeobject.lib
./.blood/test-audio.exe
foreach($fixture in 'display','rollback','providers') {
    clang "scripts/test-$fixture.c" -o ".blood/test-$fixture.exe" -Xlinker user32.lib -Xlinker advapi32.lib
    & "./.blood/test-$fixture.exe"
}
clang scripts/test-telemetry.c -o .blood/test-telemetry.exe
./.blood/test-telemetry.exe
./scripts/test-desktop.ps1 -Payload $p -Capture
```

## Skydive manual matrix

Use a disposable VM snapshot with Explorer and a second administrator available. Preserve the user's live desktop. Record build, DPI, device names, repro steps and the first unexpected result.

| Setup | Exercise | Expected |
|---|---|---|
| Two monitors at 100% and 200% | Launch Files and Task Manager on each, move across, use Alt+P with pointer on the other display, click Start just below last row | Reachable controls, stable monitor, no phantom activation |
| Trial in lab only | Open two Files windows, switch focus, try an owned dialog over borderless video, then exit video. Exercise left, double, right and overflow clicks | Stable group, no rail flash, rail returns, single intended action |
| Scratch tree and private index | Test denied subfolder, long UNC name, duplicate file, 48 matching exclusions followed by a visible file, UTF-16 and nine terms | Preserve existing data, explicit incomplete copy or query, visible refill |
| Disposable display and virtual audio endpoints | Change resolution and wait 15 seconds, then repeat and confirm. Switch output and mic, route an app, reset it, unplug during picker. Open Power from trial | Reversion then persistence, verified role defaults or visible error, Windows handoff notice |
| Task Manager and settings | Pause on a warning, resume at 10 s, scroll each inventory to end and back once. Toggle Windows light/accent with apps open. Deny Search preference write | No repeat or false gap, last page stays visible, theme refresh, checkbox reverts |
| Snapshot with secure desktop | Lock during return and simulate host loss. Unlock and verify access to both desktops, Explorer and original shell. Restore VM snapshot after testing | No secure desktop takeover or inaccessible session. Block sign-in rollout on any failure |
