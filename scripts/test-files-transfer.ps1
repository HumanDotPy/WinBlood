#Requires -Version 7.2
$ErrorActionPreference='Stop'
Push-Location (Split-Path $PSScriptRoot)
try {
    clang -Wno-deprecated-declarations scripts/test-files-transfer.c wb_native/c/theme.c -o .blood/files-transfer-test.exe -Xlinker user32.lib -Xlinker advapi32.lib -Xlinker ole32.lib -Xlinker gdi32.lib -Xlinker shell32.lib -Xlinker uuid.lib -Xlinker dwmapi.lib
    if($LASTEXITCODE){throw 'Could not compile transfer test'}
    $root=Join-Path (Resolve-Path .blood) "transfer-$([guid]::NewGuid())"
    $source=Join-Path $root 'source'
    $dest=Join-Path $root 'destination'
    New-Item -ItemType Directory -Path $source,$dest | Out-Null
    $names='alpha.txt','middle.txt','zéro.txt'
    foreach($name in $names){Set-Content -LiteralPath "$source\$name" -Value $name}
    $test=Start-Process .blood/files-transfer-test.exe -ArgumentList ('"{0}" "{1}"' -f $source,$dest) -PassThru -WindowStyle Hidden -RedirectStandardError "$root\test.err"
    if(!$test.WaitForExit(20000)){ $test.Kill(); throw 'Transfer test timed out' }
    if($test.ExitCode){Get-Content "$root\test.err";throw "Transfer failed ($($test.ExitCode))"}
    if((Get-ChildItem -LiteralPath $source).Count -ne 3 -or (Get-ChildItem -LiteralPath $dest).Count -ne 2){throw 'Unexpected file count'}
    foreach($name in $names[0,2]){
        if((Get-Content -LiteralPath "$dest\$name") -cne $name){throw "Wrong file $name"}
    }
    Write-Host 'Selection, sorting, filtering, group shell objects, Unicode OLE copy, recycle, safe undo/redo and collision checks passed'
    if((Resolve-Path $root).Path -eq $root -and (Split-Path $root) -eq (Resolve-Path .blood).Path){
        Remove-Item -LiteralPath $root -Recurse -Force
    }
} finally { Pop-Location }
