#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include "../wb_bar/c/signin.h"
int wmain(int argc,WCHAR **argv) {
    const WCHAR *prefix=L"Software\\WinBlood\\LoginTest-";
    if(argc!=3||wcsncmp(argv[1],prefix,wcslen(prefix))) return 1;
    HKEY key;
    if(RegOpenKeyExW(HKEY_CURRENT_USER,argv[1],0,KEY_SET_VALUE|KEY_QUERY_VALUE,&key)) return 2;
    int ok=!release_login(key,L"another.exe")&&release_login(key,argv[2])&&!release_login(key,argv[2]);
    RegCloseKey(key);
    return ok?0:3;
}
