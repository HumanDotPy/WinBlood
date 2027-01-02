#define LOGIN_TEST
#include "../packaging/login.c"

int wmain(int argc,WCHAR **argv) {
    const WCHAR *prefix=L"Software\\WinBlood\\LoginTest-";
    if(argc!=3||wcsncmp(argv[1],prefix,wcslen(prefix))) return 1;
    HKEY key;
    if(RegOpenKeyExW(HKEY_CURRENT_USER,argv[1],0,KEY_SET_VALUE|KEY_QUERY_VALUE,&key)) return 2;
    PROCESS_INFORMATION pi={0};
    // 1. Force the real guardian to die before its first instruction. Never let
    // the test child execute --shell against the interactive desktop.
    if(release_login(key,L"another.exe")||!start_trial(key,argv[2],CREATE_SUSPENDED,&pi)) {
        RegCloseKey(key);
        return 4;
    }
    int absent=RegQueryValueExW(key,L"Shell",NULL,NULL,NULL,NULL)==ERROR_FILE_NOT_FOUND;
    // 2. Verify monitor_bar_process detects a hung/suspended bar within startup_ms
    // and terminates it cleanly so wb-login falls back to Explorer.
    int hang_rc=monitor_bar_process(pi.hProcess,pi.dwProcessId,600,600);
    DWORD exit_code=0;
    int exited=WaitForSingleObject(pi.hProcess,2000)==WAIT_OBJECT_0&&GetExitCodeProcess(pi.hProcess,&exit_code);
    CloseHandle(pi.hProcess);
    if(!absent||hang_rc!=1||!exited||exit_code!=0xDEAD0001u||release_login(key,argv[2])) {
        RegCloseKey(key);
        return 5;
    }
    // A guardian that was once responsive must also time out if its pulses stop.
    WCHAR channel[80],bar[1024];
    wcscpy(bar,argv[2]);
    wcscpy(wcsrchr(bar,L'\\'),L"\\wb-bar.exe");
    if(!launch(bar,L" --shell",CREATE_SUSPENDED,&pi)) return 9;
    swprintf(channel,ARRAYSIZE(channel),L"Local\\WinBloodPulse_%lu",pi.dwProcessId);
    HANDLE pulse=CreateEventW(NULL,FALSE,TRUE,channel);
    int runtime=monitor_bar_process(pi.hProcess,pi.dwProcessId,1200,300);
    int killed=GetExitCodeProcess(pi.hProcess,&exit_code)&&exit_code==0xDEAD0002u;
    CloseHandle(pi.hProcess);
    if(pulse) CloseHandle(pulse);
    if(runtime!=2||!killed) return 10;
    // 3. Verify release_any_winblood_login clears valid WinBlood entries and refuses foreign/injected ones.
    const WCHAR *good_bar=L"\"C:\\Trial\\wb-bar.exe\" --sign-in-once";
    const WCHAR *bad_foreign=L"\"C:\\Other\\shell.exe\" --sign-in-once";
    const WCHAR *bad_extra=L"\"C:\\Trial\\wb-login.exe\" --sign-in-once & calc.exe";
    if(RegSetValueExW(key,L"Shell",0,REG_SZ,(const BYTE*)good_bar,(DWORD)((wcslen(good_bar)+1)*sizeof(WCHAR)))!=ERROR_SUCCESS||
       !release_any_winblood_login(key)||
       RegQueryValueExW(key,L"Shell",NULL,NULL,NULL,NULL)!=ERROR_FILE_NOT_FOUND) {
        RegCloseKey(key);
        return 6;
    }
    if(RegSetValueExW(key,L"Shell",0,REG_SZ,(const BYTE*)bad_foreign,(DWORD)((wcslen(bad_foreign)+1)*sizeof(WCHAR)))!=ERROR_SUCCESS||
       release_any_winblood_login(key)) {
        RegDeleteValueW(key,L"Shell");
        RegCloseKey(key);
        return 7;
    }
    if(RegSetValueExW(key,L"Shell",0,REG_SZ,(const BYTE*)bad_extra,(DWORD)((wcslen(bad_extra)+1)*sizeof(WCHAR)))!=ERROR_SUCCESS||
       release_any_winblood_login(key)) {
        RegDeleteValueW(key,L"Shell");
        RegCloseKey(key);
        return 8;
    }
    RegDeleteValueW(key,L"Shell");
    RegCloseKey(key);
    return 0;
}
