# WinBlood icons

Keep original transparent square PNGs and editable artwork. Build multi-image Windows ICO files with transparent 16, 20, 24, 32, 40, 48, 64, 128 and 256 pixel frames. Review the smallest frames at native size. The build looks in this directory and embeds resources before signing.

| Filename | Use |
|---|---|
| winblood.ico | Suite, Installed apps, Personalization, CLI and service fallback |
| search.ico | Search |
| task-manager.ico | Task Manager |
| files.ico | Files |
| disk.ico | Disk and Cleaner |
| bar.ico | Bar |

Run **pwsh -File packaging/icons/export.ps1** to reproduce the PNGs, ICOs and preview from the original 2496 × 1664 Gemini sheet. The W uses the [Blood favicon](https://github.com/anomalyco/blood/blob/dev/site/public/favicon.svg) red (#DC1F3A) as its midtone. The exporter retains the shading and applies transparency outside each tile. The MSI test checks every embedded frame against its ICO and loads it through Windows. Windows controls the file association for .msi packages. Artwork for Arcade and Wallpaper is separate.
