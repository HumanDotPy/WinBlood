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
static HANDLE run(WCHAR *exe,WCHAR *args) {
    WCHAR cmd[1400];
    swprintf(cmd,1400,L"\"%ls\" %ls",exe,args);
    STARTUPINFOW si={.cb=sizeof(si)};
    PROCESS_INFORMATION pi={0};
    if(!CreateProcessW(exe,cmd,NULL,NULL,FALSE,0,NULL,NULL,&si,&pi)) return NULL;
    CloseHandle(pi.hThread); return pi.hProcess;
}
int wmain(int argc,WCHAR **argv) {
    if(argc!=3||wcscmp(argv[2],L"--switch-and-return")) return 1;
    HWND shell=GetShellWindow();
    if(!shell||!on_desktop(L"Default")||OpenMutexW(SYNCHRONIZE,FALSE,L"Local\\WinBloodDesktopGuardian")) return 2;
    HDESK original=OpenDesktopW(L"Default",0,FALSE,DESKTOP_SWITCHDESKTOP);
    if(!original) return 3;
    HANDLE guardian=run(argv[1],L"--desktop");
    if(!guardian) return 4;
    int entered=0;
    for(int i=0;i<500;i++) {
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
