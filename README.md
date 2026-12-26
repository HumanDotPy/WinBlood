# WinBlood

[![Windows build](https://github.com/HumanDotPy/WinBlood/actions/workflows/nightly.yml/badge.svg)](https://github.com/HumanDotPy/WinBlood/actions/workflows/nightly.yml)

Native desktop utilities for Windows x64 built with [Blood](https://github.com/anomalyco/blood) and Win32.

![WinBlood, Search, Task Manager, Files, Disk and Bar at Windows icon sizes](packaging/icons/preview.png)

**[Nightly builds](https://github.com/HumanDotPy/WinBlood/releases) are unsigned and experimental. Test in a disposable Windows VM.** No stable version has shipped.

- Search local apps, settings and indexed files. Ctrl+H includes hidden results until Search closes. No web search.
- Inspect resource use, process groups and Flight Recorder in Task Manager.
- Browse folders in tabs, inspect disk usage and try a desktop bar alongside Explorer. Bar clipboard history is off by default. Enable it from Clipboard for the current session.
- Adjust colors, accents and Bar behavior from WinBlood Personalization.

## Installing a nightly

Download the x64 MSI and its SHA-256 sidecar from the same release. Compare the result of **Get-FileHash** against the published checksum. A checksum verifies file integrity. The nightly has no publisher signature.

The installer adds Start menu shortcuts and an automatic Local System indexing service, ZrqFindSvc, configured for the installing account. Setup blocks existing unmanaged installations. Leave them in place and use a clean VM. Explorer, Windows Search and the sign-in shell remain unchanged.

The optional update feature checks GitHub Releases while a WinBlood app is running, at most every six hours for nightly users. Checks send no search terms. You can also use **Check for WinBlood updates** in Start. Updates require manual installation. Use Windows Installed apps to change or remove WinBlood. Personal settings remain.

## Building

Use PowerShell 7 on Windows x64 with Blood 0.0.22, LLVM 21.1.8, the Windows SDK, Visual Studio C++ tools and .NET SDK. The [workflow](.github/workflows/nightly.yml) pins tool downloads and checks the assembled installer.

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
