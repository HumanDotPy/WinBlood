// Interactive only. Remain on Default as an independent rollback guard.
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
static int on_desktop(LPCWSTR name) {
    HDESK d=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    WCHAR actual[128]; DWORD bytes;
    if(!d) return 0;
    int match=GetUserObjectInformationW(d,UOI_NAME,actual,sizeof(actual),&bytes)&&!_wcsicmp(actual,name);
    CloseDesktop(d);
    return match;
}
static DWORD guardian_thread;
static HANDLE run(WCHAR *exe,WCHAR *args) {
    WCHAR cmd[1400];
    swprintf(cmd,1400,L"\"%ls\" %ls",exe,args);
    STARTUPINFOW si={.cb=sizeof(si)};
    PROCESS_INFORMATION pi={0};
    if(!CreateProcessW(exe,cmd,NULL,NULL,FALSE,0,NULL,NULL,&si,&pi)) return NULL;
    if(!guardian_thread) guardian_thread=pi.dwThreadId;
    CloseHandle(pi.hThread); return pi.hProcess;
}
static BOOL CALLBACK find_host(HWND h,LPARAM ptr) {
    WCHAR cls[64];
    if(GetClassNameW(h,cls,64)&&!wcscmp(cls,L"WinBloodControl")) {
        *(HWND*)ptr=h; return FALSE;
    }
    return TRUE;
}
static DWORD WINAPI post_return(void *p) {
    HDESK trial=OpenDesktopW(L"WinBloodTrial",0,FALSE,GENERIC_ALL);
    if(!trial||!SetThreadDesktop(trial)) return 1;
    HWND h=FindWindowW(L"WinBloodControl",NULL);
    return !h||h!=(HWND)p||!PostMessageW(h,WM_HOTKEY,1,0);
}
static int roundtrip(void) {
    HWND control=NULL;
    HDESK trial=OpenDesktopW(L"WinBloodTrial",0,FALSE,DESKTOP_READOBJECTS|DESKTOP_ENUMERATE);
    if(!trial) return 0;
    EnumDesktopWindows(trial,find_host,(LPARAM)&control);
    CloseDesktop(trial);
    if(!control||!on_desktop(L"Default")) return 0;
    for(int i=0;i<2;i++) {
        ULONGLONG t=GetTickCount64();
        if(!PostThreadMessageW(guardian_thread,WM_HOTKEY,1,0)) return 0;
        for(int j=0;j<150&&!on_desktop(L"WinBloodTrial");j++) Sleep(20);
        if(!on_desktop(L"WinBloodTrial")) return 0;
        printf("Enter %llu ms, ",GetTickCount64()-t);
        Sleep(300);
        t=GetTickCount64();
        HANDLE thread=CreateThread(NULL,0,post_return,control,0,NULL);
        DWORD result=1;
        if(!thread||WaitForSingleObject(thread,2000)!=WAIT_OBJECT_0||!GetExitCodeThread(thread,&result)||result) return 0;
        CloseHandle(thread);
        for(int j=0;j<150&&!on_desktop(L"Default");j++) Sleep(20);
        HWND same=NULL;
        trial=OpenDesktopW(L"WinBloodTrial",0,FALSE,DESKTOP_READOBJECTS|DESKTOP_ENUMERATE);
        if(!trial) return 0;
        EnumDesktopWindows(trial,find_host,(LPARAM)&same);
        CloseDesktop(trial);
        if(!on_desktop(L"Default")||same!=control) {
            printf("Return input %d, host valid %d, error %lu\n",on_desktop(L"Default"),IsWindow(control),GetLastError());
            return 0;
        }
        printf("return %llu ms with same host\n",GetTickCount64()-t);
        Sleep(300);
    }
    return 1;
}
// An already-running switcher is left running. No wb-bar command participates
// in the return. Keep a separate Default handle in case the helper fails.
static int rescue_test(WCHAR *helper) {
    HWND shell=GetShellWindow(),tray=FindWindowW(L"Shell_TrayWnd",NULL);
    if(!shell||!tray||!on_desktop(L"Default")||GetFileAttributesW(helper)==INVALID_FILE_ATTRIBUTES) return 6;
    HDESK home=OpenDesktopW(L"Default",0,FALSE,DESKTOP_SWITCHDESKTOP);
    HANDLE enter=OpenEventW(EVENT_MODIFY_STATE,FALSE,L"Local\\WinBloodEnter");
    if(!home||!enter||!SetEvent(enter)) return 7;
    for(int i=0;i<250&&!on_desktop(L"WinBloodTrial");i++) Sleep(20);
    int entered=on_desktop(L"WinBloodTrial");
    HANDLE recovery=entered?run(helper,L"--restore-explorer"):NULL;
    DWORD code=1;
    if(recovery&&WaitForSingleObject(recovery,5000)==WAIT_OBJECT_0) GetExitCodeProcess(recovery,&code);
    int returned=on_desktop(L"Default");
    if(!returned&&on_desktop(L"WinBloodTrial")) SwitchDesktop(home);
    int intact=GetShellWindow()==shell&&FindWindowW(L"Shell_TrayWnd",NULL)==tray&&
        SendMessageTimeoutW(shell,WM_NULL,0,0,SMTO_ABORTIFHUNG,1000,NULL)&&
        SendMessageTimeoutW(tray,WM_NULL,0,0,SMTO_ABORTIFHUNG,1000,NULL);
    printf("Trial entered %d, independent rescue %lu, Default active %d, original Explorer responsive %d\n",
        entered,code,returned,intact);
    return entered&&!code&&returned&&intact?0:8;
}
int wmain(int argc,WCHAR **argv) {
    if(argc==3&&!wcscmp(argv[2],L"--test-rescue")) return rescue_test(argv[1]);
    int toggle=argc==3&&!wcscmp(argv[2],L"--test-toggle");
    if(argc!=3||(!toggle&&wcscmp(argv[2],L"--switch-and-return"))) return 1;
    HWND shell=GetShellWindow();
    if(!shell||!on_desktop(L"Default")||OpenMutexW(SYNCHRONIZE,FALSE,L"Local\\WinBloodDesktopGuardian")) return 2;
    HDESK original=OpenDesktopW(L"Default",0,FALSE,DESKTOP_SWITCHDESKTOP);
    if(!original) return 3;
    HANDLE guardian=run(argv[1],toggle?L"--switcher":L"--desktop");
    if(!guardian) return 4;
    int entered=0;
    if(toggle) {
        for(int i=0;i<500;i++) {
            if(!RegisterHotKey(NULL,20,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,VK_BACK)) break;
            UnregisterHotKey(NULL,20);
            if(WaitForSingleObject(guardian,50)!=WAIT_TIMEOUT) break;
        }
        Sleep(100);
        entered=roundtrip();
    } else for(int i=0;i<500;i++) {
        if(on_desktop(L"WinBloodTrial")) { entered=1; break; }
        if(WaitForSingleObject(guardian,50)!=WAIT_TIMEOUT) break;
    }
    if(entered) Sleep(800);
    HANDLE back=run(argv[1],L"--return");
    DWORD rc=1,exit_code=1;
    if(back&&WaitForSingleObject(back,1500)==WAIT_OBJECT_0) GetExitCodeProcess(back,&rc);
    for(int i=0;i<40&&!on_desktop(L"Default");i++) Sleep(50);
    int restored=on_desktop(L"Default");
    if(!restored&&on_desktop(L"WinBloodTrial")) SwitchDesktop(original);
    if(WaitForSingleObject(guardian,5000)==WAIT_OBJECT_0) GetExitCodeProcess(guardian,&exit_code);
    printf("Entered %d, return %lu, automatic rollback %d, guardian %lu, original shell intact %d\n",
        entered,rc,restored,exit_code,shell==GetShellWindow());
    return entered&&!rc&&restored&&!exit_code&&shell==GetShellWindow()?0:5;
}
