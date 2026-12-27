#Requires -Version 7.2
param([Parameter(Mandatory)][string]$Exe)
$ErrorActionPreference='Stop'
$root=New-Item -Type Directory -Path (Join-Path ([IO.Path]::GetTempPath()) "wb-zip-$([guid]::NewGuid())")
$source=New-Item -Type Directory "$root\input"
$empty=New-Item -Type Directory "$source\Empty"
$dest="$root\archive.zip"
function Invoke-Pack([string]$Target) {
    $p=Start-Process -FilePath $Exe -ArgumentList "zip ""$source"" ""$Target""" -WindowStyle Hidden -PassThru -Wait
    return $p.ExitCode
}
try {
    [IO.File]::WriteAllText("$source\café-文件.txt","sample")
    $big=[IO.File]::Create("$source\large.bin")
    try { $big.SetLength(65MB) } finally { $big.Dispose() }
    if((Invoke-Pack $dest) -ne 0){throw 'Packing failed'}
    $archive=[IO.Compression.ZipFile]::OpenRead($dest)
    try {
        if($archive.GetEntry('large.bin').Length -ne 65MB -or !$archive.GetEntry('Empty/')){throw 'Lost large file or empty directory'}
        $reader=[IO.StreamReader]::new($archive.GetEntry('café-文件.txt').Open())
        try {if($reader.ReadToEnd() -ne 'sample'){throw 'UTF-8 member mismatch'}} finally {$reader.Dispose()}
    } finally {$archive.Dispose()}
    $digest=(Get-FileHash $dest).Hash
    if((Invoke-Pack $dest) -eq 0 -or (Get-FileHash $dest).Hash -ne $digest){throw 'Destination overwrite'}
    $locked=[IO.File]::Open("$source\large.bin",'Open','Read','None')
    try {
        if((Invoke-Pack "$root\incomplete.zip") -eq 0 -or (Test-Path "$root\incomplete.zip")){throw 'Partial ZIP left behind'}
    } finally {$locked.Dispose()}
    Write-Host 'ZIP checks passed for Unicode, 65 MiB, empty directory, collision and locked member'
} finally {
    $expected=[IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
    if($root.Parent.FullName -eq $expected -and $root.Name -match '^wb-zip-[a-f0-9-]{36}$'){
        Remove-Item -LiteralPath $root.FullName -Recurse -Force
    }
}
