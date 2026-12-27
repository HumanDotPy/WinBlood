#Requires -Version 7.2
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Baseline,
    [string]$Unmodified,
    [string]$OldBin="$env:LOCALAPPDATA\Programs\Blood\bin",
    [Parameter(Mandatory)][string]$NewBin,
    [ValidateSet('Build','Query','Files')][string]$Phase='Build'
)
$ErrorActionPreference='Stop'
$trees=@{22=(Resolve-Path $Baseline).Path; 25=(Split-Path $PSScriptRoot)}
if($Unmodified){$trees['stock25']=(Resolve-Path $Unmodified).Path}
$bins=@{22=$OldBin;25=$NewBin}
$out="$env:LOCALAPPDATA\WinBloodLab\$Phase-$([guid]::NewGuid())"
New-Item -Type Directory $out | Out-Null
Write-Host $out
$csv="$out\results.csv"
function Get-Order([int]$Trial){
    if($Unmodified -and $Phase -ne 'Build'){
        $order=22,'stock25',25
        foreach($offset in 0..2){$order[($Trial+$offset)%3]}
        return
    }
    if($Trial%2){22,25}else{25,22}
}
if($Phase -eq 'Build'){
    $oldStore=$env:BLOOD_DB
    $oldCache=$env:BLOOD_CACHE_DIR
    $oldPath=$env:PATH
    Push-Location
    try{
        foreach($i in 1..3){
            foreach($v in (Get-Order $i)){
                Set-Location $trees[$v]
                $env:PATH="$($bins[$v]);$oldPath"
                $pair="$out\$i-$v"
                New-Item -Type Directory $pair | Out-Null
                $env:BLOOD_DB="$pair\db"
                $env:BLOOD_CACHE_DIR="$pair\cache"
                $compiler="$($bins[$v])\blood.exe"
                if((& $compiler --version) -notlike "blood 0.0.$v *"){throw 'Wrong compiler'}
                foreach($mode in 'cold','warm'){
                    $sw=[Diagnostics.Stopwatch]::StartNew()
                    & $compiler build zrq_find.main -o "$pair\find.exe" *> "$pair\$mode.log"
                    $sw.Stop()
                    if($LASTEXITCODE){throw "Build failed in $pair"}
                    [pscustomobject]@{version=$v;trial=$i;mode=$mode;ms=$sw.Elapsed.TotalMilliseconds;bytes=(Get-Item "$pair\find.exe").Length} |
                        Export-Csv $csv -Append
                }
            }
        }
    }finally{
        Pop-Location
        $env:PATH=$oldPath
        $env:BLOOD_DB=$oldStore
        $env:BLOOD_CACHE_DIR=$oldCache
    }
    return
}

$fixture=New-Item -Type Directory "$out\fixture"
if($Phase -eq 'Files'){
    $names=1..1000 | ForEach-Object {"entry-$_.txt"}
    foreach($name in $names){[IO.File]::WriteAllText("$fixture\$name",'test')}
    $expected=($names | Sort-Object) -join '|'
    $reference=$null
    foreach($i in 0..30){
        foreach($v in (Get-Order $i)){
            $file="$($trees[$v])\artifacts\WinBlood-0.3.0-Nightly-local\payload\wb-files.exe"
            $sw=[Diagnostics.Stopwatch]::StartNew()
            $raw=& $file ls "$fixture" | Out-String
            $sw.Stop()
            if($LASTEXITCODE){throw 'Listing failed'}
            $result=$raw | ConvertFrom-Json
            if($result.total_files -ne 1000 -or $result.total_bytes -ne 4000 -or
                (($result.entries.name | Sort-Object) -join '|') -cne $expected){throw "Wrong listing version=$v trial=$i files=$($result.total_files) bytes=$($result.total_bytes) count=$($result.entries.Count)"}
            $result.elapsed_ms=0
            $canonical=$result | ConvertTo-Json -Compress -Depth 5
            if(!$reference){$reference=$canonical}
            if($canonical -cne $reference){throw 'Listing differs'}
            if($i){
                [pscustomobject]@{version=$v;trial=$i;ms=$sw.Elapsed.TotalMilliseconds;entries=$result.total_files} |
                    Export-Csv $csv -Append
            }
        }
    }
    return
}
foreach($i in 1..10000){
    $tag=if($i%500){'ordinary'}else{'needle'}
    [IO.File]::WriteAllText("$fixture\$tag-$i.txt",'')
}
$exe=@{}
foreach($v in $trees.Keys){
    $exe[$v]="$($trees[$v])\artifacts\WinBlood-0.3.0-Nightly-local\payload\zrq-find.exe"
    & $exe[$v] index --dirs "$fixture" --idx "$out\$v.idx"
    if($LASTEXITCODE){throw 'Index failed'}
}
$expected=$null
foreach($i in 0..30){
    foreach($v in (Get-Order $i)){
        $index=if($i -eq 0){$v}else{22}
        $sw=[Diagnostics.Stopwatch]::StartNew()
        $raw=& $exe[$v] q needle --idx "$out\$index.idx" --json
        $sw.Stop()
        if($LASTEXITCODE){throw 'Query failed'}
        $result=$raw | ConvertFrom-Json
        if($result.source -ne 'disk' -or $result.matched_total -ne 20 -or $result.returned -ne 20){throw 'Unexpected hits'}
        $hits=($result.hits.path | Sort-Object) -join '|'
        if(!$expected){$expected=((1..20 | ForEach-Object {"$fixture\needle-$($_*500).txt"}) | Sort-Object) -join '|'}
        if($hits -cne $expected){throw 'Wrong file list'}
        if($i){
            [pscustomobject]@{version=$v;trial=$i;ms=$sw.Elapsed.TotalMilliseconds;scan_us=$result.elapsed_us;entries=$result.index_entries} |
                Export-Csv $csv -Append
        }
    }
}
