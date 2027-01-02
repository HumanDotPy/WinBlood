#pragma once
#include <wctype.h>

// An explicit one-login trial only claims a missing per-user override. Never
// overwrite or remove an administrator's or another shell's configuration.
static int is_winblood_login_cmd(const WCHAR *actual) {
    if(!actual||actual[0]!=L'"'||!iswalpha(actual[1])||actual[2]!=L':'||actual[3]!=L'\\') return 0;
    const WCHAR *quote=wcschr(actual+1,L'"');
    if(!quote||wcscmp(quote,L"\" --sign-in-once")) return 0;
    size_t len=(size_t)(quote-(actual+1));
    static const WCHAR login_tail[]=L"\\wb-login.exe";
    static const WCHAR bar_tail[]=L"\\wb-bar.exe";
    if(len>=ARRAYSIZE(login_tail)-1&&!_wcsnicmp(quote-(ARRAYSIZE(login_tail)-1),login_tail,ARRAYSIZE(login_tail)-1)) return 1;
    if(len>=ARRAYSIZE(bar_tail)-1&&!_wcsnicmp(quote-(ARRAYSIZE(bar_tail)-1),bar_tail,ARRAYSIZE(bar_tail)-1)) return 1;
    return 0;
}

static int release_login(HKEY key,const WCHAR *exe) {
    WCHAR expected[1100],actual[1100];
    if(wcslen(exe)>=1024) return 0;
    swprintf(expected,ARRAYSIZE(expected),L"\"%ls\" --sign-in-once",exe);
    DWORD type=0,bytes=sizeof(actual);
    if(RegQueryValueExW(key,L"Shell",NULL,&type,(BYTE*)actual,&bytes)!=ERROR_SUCCESS||
       type!=REG_SZ||bytes!=(wcslen(expected)+1)*sizeof(WCHAR)||memcmp(actual,expected,bytes)) return 0;
    if(RegDeleteValueW(key,L"Shell")!=ERROR_SUCCESS) return 0;
    return RegFlushKey(key)==ERROR_SUCCESS&&RegQueryValueExW(key,L"Shell",NULL,NULL,NULL,NULL)==ERROR_FILE_NOT_FOUND;
}

// Safe emergency Undo: removes HKCU Winlogon\Shell only if it is an authentic
// WinBlood --sign-in-once registration. Never deletes a foreign shell.
static int release_any_winblood_login(HKEY key) {
    WCHAR actual[1100]={0};
    DWORD type=0,bytes=sizeof(actual)-sizeof(WCHAR);
    LONG rc=RegQueryValueExW(key,L"Shell",NULL,&type,(BYTE*)actual,&bytes);
    if(rc==ERROR_FILE_NOT_FOUND) return 1;
    if(rc!=ERROR_SUCCESS||type!=REG_SZ||!is_winblood_login_cmd(actual)) return 0;
    if(RegDeleteValueW(key,L"Shell")!=ERROR_SUCCESS) return 0;
    return RegFlushKey(key)==ERROR_SUCCESS&&RegQueryValueExW(key,L"Shell",NULL,NULL,NULL,NULL)==ERROR_FILE_NOT_FOUND;
}
