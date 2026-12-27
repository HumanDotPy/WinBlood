#Requires -Version 7.2
param([Parameter(Mandatory)][string]$Payload)
$ErrorActionPreference='Stop'
$root=Join-Path ([IO.Path]::GetTempPath()) "wb-integrity-$([guid]::NewGuid())"
$source=Join-Path $root source
$dest=Join-Path $root dest
$files=Join-Path $Payload wb-files.exe
function Invoke-Fixture([string]$Exe,[string]$Arguments,[int]$Code=0) {
    $p=Start-Process -FilePath $Exe -ArgumentList $Arguments -PassThru -Wait -WindowStyle Hidden -RedirectStandardOutput "$root\result.txt"
    if($p.ExitCode -ne $Code){throw "$Arguments returned $($p.ExitCode), expected $Code"}
    Get-Content "$root\result.txt" -Raw -Encoding utf8
}
try {
    [IO.Directory]::CreateDirectory($source) | Out-Null
    $null=Invoke-Fixture "$Payload\wb-bar.exe" '--display-probe'
    foreach($name in @((('文'*230)+'.jpg'),(('ф'*130)+'.txt'))){
        [IO.File]::WriteAllText("$source\$name",'payload')
    }
    $list=Invoke-Fixture $files "ls ""$source""" | ConvertFrom-Json
    if($list.entries.Count -ne 2){throw 'Listing missing a Unicode component'}
    $disk=Invoke-Fixture "$Payload\wb-disk.exe" "scan ""$source"""
    if(!$disk.Contains('文'*230) -or !$disk.Contains('ф'*130)){throw 'Disk omitted Unicode rows'}
    $copy=Invoke-Fixture $files "copy ""$source"" ""$dest""" | ConvertFrom-Json
    if($copy.files_copied -ne 2 -or $copy.failed){throw 'Copy counts'}
    foreach($item in $list.entries){
        if([IO.File]::ReadAllText("$dest\$($item.name)") -ne 'payload'){throw 'Unicode content mismatch'}
        [IO.File]::WriteAllText("$dest\$($item.name)",'preserve')
    }
    $copy=Invoke-Fixture $files "copy ""$source"" ""$dest""" 1 | ConvertFrom-Json
    if($copy.failed -ne 2){throw 'Collision counts'}
    foreach($item in $list.entries){
        if([IO.File]::ReadAllText("$dest\$($item.name)") -ne 'preserve'){throw 'Destination overwritten'}
    }
    $deep=$source+('\d'*34)
    [IO.Directory]::CreateDirectory($deep) | Out-Null
    [IO.File]::WriteAllText("$deep\a.txt",'deep')
    New-Item -ItemType Junction -Path "$source\loop" -Target $source | Out-Null
    try {
        $copy=Invoke-Fixture $files "copy ""$source"" ""$root\other""" 1 | ConvertFrom-Json
        if($copy.failed -ne 2 -or $copy.files_copied -ne 2){throw "Subtree omission counts $copy"}
    } finally { [IO.Directory]::Delete("$source\loop") }
    Write-Host 'Unicode listing, disk scan, long copy, collisions, depth and junction checks passed'
} finally {
    if([IO.Path]::GetDirectoryName($root) -eq [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetTempPath()) -and (Split-Path $root -Leaf) -like 'wb-integrity-*'){
        Remove-Item -LiteralPath $root -Recurse -Force
    }
}
