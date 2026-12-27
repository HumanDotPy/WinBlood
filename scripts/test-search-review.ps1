$ErrorActionPreference='Stop'
$test=Join-Path $PSScriptRoot '..\.blood\search-review.exe'
clang "$PSScriptRoot/test-search-review.c" "$PSScriptRoot/../zrq_find_svc/c/zrqs2_engine.c" -o $test -Xlinker advapi32.lib -Xlinker psapi.lib
if($LASTEXITCODE){throw 'Search fixture compilation failed'}
$root=Join-Path ([IO.Path]::GetTempPath()) "wb-query-$([guid]::NewGuid())"
try {
    [IO.Directory]::CreateDirectory("$root\data") | Out-Null
    foreach($i in 0..239){
        $name=if($i -lt 100){'a{0:d3}-needle.txt' -f $i}else{"needle$i.txt"}
        [IO.File]::WriteAllText("$root\data\$name",'x')
    }
    [IO.File]::WriteAllText("$root\data\content-a.txt",('x'*5MB)+"tailtext")
    [IO.File]::WriteAllText("$root\data\content-b.txt",'tailtext',[Text.Encoding]::Unicode)
    [IO.File]::WriteAllText("$root\data\content-c.txt",('x'*65533)+"Éclair")
    [IO.Directory]::CreateDirectory("$root\data\blocked") | Out-Null
    foreach($i in 0..199){ [IO.File]::WriteAllText("$root\data\blocked\filter$i.txt",'x') }
    [IO.File]::WriteAllText("$root\data\visible-filter.txt",'x')
    & $test "$root\data" "$root\fixture.snap" ([Security.Principal.WindowsIdentity]::GetCurrent().User.Value)
    if($LASTEXITCODE){throw 'Search regression'}
} finally {
    if([IO.Path]::GetDirectoryName($root) -eq [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetTempPath()) -and (Split-Path $root -Leaf) -like 'wb-query-*'){
        Remove-Item -LiteralPath $root -Recurse -Force
    }
}
