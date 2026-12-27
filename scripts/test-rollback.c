// Exercise the real guardian with fake input desktops. No SwitchDesktop import.
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
static ULONGLONG now;
static int input,cancel,attempts;
static HDESK WINAPI fake_input(DWORD flags,BOOL inherit,ACCESS_MASK access) {
    return (HDESK)(UINT_PTR)input;
}
static BOOL WINAPI fake_name(HANDLE h,int type,PVOID buf,DWORD cap,LPDWORD bytes) {
    if(!h||type!=UOI_NAME) return FALSE;
    wcscpy_s(buf,cap/sizeof(WCHAR),(UINT_PTR)h==1?L"Default":(UINT_PTR)h==2?L"WinBloodTrial":L"Other");
    return TRUE;
}
static BOOL WINAPI fake_switch(HDESK h) {
    attempts++;
    if(input!=2||(UINT_PTR)h!=1) return FALSE;
    input=1;return TRUE;
}
static DWORD WINAPI fake_wait(HANDLE h,DWORD duration) {
    now+=duration;
    return cancel?WAIT_OBJECT_0:WAIT_TIMEOUT;
}
#define GetTickCount64() now
#define OpenInputDesktop fake_input
#define SwitchDesktop fake_switch
#define GetUserObjectInformationW fake_name
#define OpenDesktopW(a,b,c,d) ((HDESK)1)
#define CloseDesktop(h) ((BOOL)1)
#define WaitForSingleObject fake_wait
#include "../wb_bar/c/session.c"
int main(void) {
    home=(HDESK)1;
    wcscpy_s(name,80,L"WinBloodTrial");
    visible=1;
    if(rollback()||now!=30000||GetLastError()!=ERROR_TIMEOUT||attempts) return 1;
    if(rollback()||now!=30000) return 2;
    input=3;
    if(return_from_trial()||attempts) return 3;
    input=2;
    if(!return_from_trial()||attempts!=1||input!=1||!rollback()||visible) return 4;
    visible=1;input=0;cancel=1;
    if(rollback()||GetLastError()!=ERROR_CANCELLED||now>30500) return 5;
    input=2;
    if(!rollback()||input!=1||visible||attempts!=2) return 6;
    puts("Secure desktop, shared deadline, cancellation, orphan return and retry passed");
    return 0;
}
