#pragma once
// An explicit one-login trial only claims a missing per-user override. Never
// overwrite or remove an administrator's or another shell's configuration.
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
