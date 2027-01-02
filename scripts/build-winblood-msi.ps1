#Requires -Version 7.2
[CmdletBinding()]
param(
    [ValidatePattern('^(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,4})$')]
    [string]$Version='0.3.0',
    [ValidateSet('Stable','Nightly')][string]$Channel='Nightly',
    [ValidatePattern('^[A-Za-z0-9-]+/[A-Za-z0-9_-][A-Za-z0-9_.-]*$')]
    [string]$Repository='HumanDotPy/WinBlood',
    [switch]$Release,
    [switch]$PublicNightly,
    [ValidatePattern('^[a-fA-F0-9]{40}$')][string]$Certificate,
    [string]$SignTool='signtool.exe'
)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot
& "$PSScriptRoot/Assert-Blood.ps1"
$ver=[version]$Version
if($ver.Major -gt 255 -or $ver.Minor -gt 255 -or $ver.Build -gt 65535){throw 'Version exceeds MSI limits'}
if($Repository.Length -gt 150 -or $Repository.Contains('..')){throw 'Invalid repository'}
if($PublicNightly -and ($Release -or $Channel -ne 'Nightly')){throw 'Unsigned publishing is restricted to nightly prereleases'}
if($Release -and !$Certificate){throw 'Release builds require a signing certificate'}
function Protect-Artifact([string]$File) {
    if(!$Release){return}
    & $SignTool sign /sha1 $Certificate /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 $File
    if($LASTEXITCODE){throw "Signing failed for $File"}
    $sig=Get-AuthenticodeSignature -LiteralPath $File
    if($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Thumbprint -ne $Certificate -or !$sig.TimeStamperCertificate){
        throw "Invalid or untimestamped signature on $File"
    }
}
Push-Location $root
try {
    . "$root\packaging\Resources.ps1"
    $icons="$root\packaging\icons"
    $hasIcon=[int](Test-Path "$icons\winblood.ico")
    $wix="$root\.blood\wix\wix.exe"
    if(!(Test-Path $wix)){throw 'Install WiX as documented in docs/DISTRIBUTION.md'}
    $kind=if($Release){'release'}elseif($PublicNightly){'prerelease'}else{'local'}
    $out="$root\artifacts\WinBlood-$Version-$Channel-$kind"
    $stage="$out\payload"
    New-Item -ItemType Directory -Force $stage | Out-Null
    # Ship the licensed x64 app-local runtime from the VS redistributable tree.
    # Never harvest the host's System32 copy.
    $vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $crt=& $vswhere -products '*' -find 'VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT\vcruntime140.dll' |
        Sort-Object { [version]([Diagnostics.FileVersionInfo]::GetVersionInfo($_).FileVersion -split ' ')[0] } -Descending |
        Select-Object -First 1
    if(!$crt){throw 'Install the Visual Studio x64 C++ redistributable build files'}
    $sig=Get-AuthenticodeSignature -LiteralPath $crt
    if($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch ', O=Microsoft Corporation,'){
        throw "Untrusted runtime $crt"
    }
    Copy-Item -LiteralPath $crt -Destination "$stage\vcruntime140.dll" -Force
    Copy-Item -LiteralPath "$root\packaging\WinBlood-Recover-Explorer.cmd" -Destination $stage -Force
    foreach($helper in 'worktree-lease.ps1','worktree-maintenance.ps1'){
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $helper) -Destination $stage -Force
    }
    $apps='wb_setup','wb_bar','wb_disk','wb_files','zrq_find','zrq_find_svc','zrq_ui','zrq_gov','zrq_gov_tray'
    foreach($app in $apps){
        $file="$stage\$($app.Replace('_','-')).exe"
        & blood build "$app.main" -o $file
        if($LASTEXITCODE){throw "Failed to build $app"}
        Set-WinBloodResources $file $Version $icons "$out\resources"
        Protect-Artifact $file
    }
    $login="$stage\wb-login.exe"
    clang packaging/login.c -O2 -o $login -Xlinker /subsystem:windows -Xlinker user32.lib -Xlinker advapi32.lib
    if($LASTEXITCODE){throw 'Failed to build one-login recovery'}
    Set-WinBloodResources $login $Version $icons "$out\resources"
    Protect-Artifact $login
    $nightly=[int]($Channel -eq 'Nightly')
    $repo=if($Release -or $PublicNightly){$Repository}else{''}
    '[Updates]',"Repository=$repo","Version=$Version","Nightly=$nightly" | Set-Content "$stage\updates.ini" -Encoding ascii
    '[Updates]','Enabled=1' | Set-Content "$stage\automatic.ini" -Encoding ascii
    $name=if($Release){"WinBlood-$Version-$Channel-x64"}else{"WinBlood-$Version-$Channel-x64-UNSIGNED"}
    $msi="$out\$name.msi"
    $auto=if($Release -or $PublicNightly){1}else{2}
    & $wix build packaging/WinBlood.wxs -ext WixToolset.UI.wixext/4.0.6 -arch x64 -d "Payload=$stage" -d "Version=$Version" -d "AutoLevel=$auto" -d "Channel=$Channel" -d "HasIcon=$hasIcon" -o $msi
    if($LASTEXITCODE){throw 'MSI build failed'}
    Protect-Artifact $msi
    & "$PSScriptRoot\test-winblood-msi.ps1" -Msi $msi -Payload $stage -Version $Version
    "$((Get-FileHash $msi).Hash.ToLowerInvariant())  $name.msi" | Set-Content "$msi.sha256" -Encoding ascii
    Write-Host "Verified $msi"
} finally { Pop-Location }
