#define LOGIN_TEST
#include "../packaging/login.c"
int wmain(int argc,WCHAR **argv) {
    const WCHAR *prefix=L"Software\\WinBlood\\LoginTest-";
    if(argc!=3||wcsncmp(argv[1],prefix,wcslen(prefix))) return 1;
    HKEY key;
    if(RegOpenKeyExW(HKEY_CURRENT_USER,argv[1],0,KEY_SET_VALUE|KEY_QUERY_VALUE,&key)) return 2;
    PROCESS_INFORMATION pi={0};
    // Force the real guardian to die before its first instruction. Never let
    // the test child execute --shell against the interactive desktop.
    if(release_login(key,L"another.exe")||!start_trial(key,argv[2],CREATE_SUSPENDED,&pi)) return 4;
    int absent=RegQueryValueExW(key,L"Shell",NULL,NULL,NULL,NULL)==ERROR_FILE_NOT_FOUND;
    int ok=TerminateProcess(pi.hProcess,0xc0000005)&&WaitForSingleObject(pi.hProcess,5000)==WAIT_OBJECT_0&&
        absent&&RegQueryValueExW(key,L"Shell",NULL,NULL,NULL,NULL)==ERROR_FILE_NOT_FOUND&&!release_login(key,argv[2]);
    CloseHandle(pi.hProcess);
    RegCloseKey(key);
    return ok?0:3;
}
