#pragma once
#include <windows.h>
#include <wchar.h>

static BOOL wb_neighbor(WCHAR *out, const WCHAR *file) {
    DWORD n=GetModuleFileNameW(NULL,out,MAX_PATH);
    if(!n || n>=MAX_PATH) return FALSE;
    WCHAR *base=wcsrchr(out,L'\\');
    return base && wcscpy_s(base+1,MAX_PATH-(base+1-out),file)==0;
}

#define WB_CHECK_KEY L"Software\\WinBlood\\Updates"
static BOOL wb_due(BOOL nightly) {
    FILETIME time;
    GetSystemTimeAsFileTime(&time);
    ULARGE_INTEGER now={.LowPart=time.dwLowDateTime,.HighPart=time.dwHighDateTime};
    ULONGLONG last=0;
    DWORD size=sizeof(last);
    RegGetValueW(HKEY_CURRENT_USER,WB_CHECK_KEY,nightly?L"Nightly":L"Stable",
                 RRF_RT_REG_QWORD,NULL,&last,&size);
    return now.QuadPart<last || now.QuadPart-last>=(nightly?6ULL:24ULL)*36000000000ULL;
}
