#pragma once
static const WCHAR stop_name[]=L"Local\\WinBloodDesktopReturn";
#define WB_SWITCHER 7
#define WB_KEYS (WM_APP+92)
#define WB_MODS (MOD_CONTROL|MOD_ALT|MOD_NOREPEAT)
#define WB_PARK L"Local\\WinBloodPark"
#define WB_ENTER L"Local\\WinBloodEnter"
static inline int signal_switch(LPCWSTR key) {
    HANDLE h=OpenEventW(EVENT_MODIFY_STATE,FALSE,key);
    if(!h) return 0;
    BOOL ok=SetEvent(h);
    CloseHandle(h);
    return ok;
}
