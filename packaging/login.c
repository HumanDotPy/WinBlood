// Minimal one-login bootstrap. No Blood runtime, shell UI or companion DLLs.
// Consume the exact registration durably before loading any desktop code.
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include "../wb_bar/c/signin.h"

static int launch(WCHAR *path,const WCHAR *args,DWORD flags,PROCESS_INFORMATION *pi) {
    WCHAR command[1100];
    STARTUPINFOW si={.cb=sizeof(si)};
    if(swprintf(command,ARRAYSIZE(command),L"\"%ls\"%ls",path,args)<0) return 0;
    if(!CreateProcessW(path,command,NULL,NULL,FALSE,flags,NULL,NULL,&si,pi)) return 0;
    CloseHandle(pi->hThread);
    return 1;
}

static int start_trial(HKEY key,const WCHAR *self,DWORD flags,PROCESS_INFORMATION *pi) {
    WCHAR bar[1024];
    if(!release_login(key,self)) return 0;
    wcscpy(bar,self);
    WCHAR *leaf=wcsrchr(bar,L'\\');
    if(!leaf||_wcsicmp(leaf,L"\\wb-login.exe")) return 0;
    wcscpy(leaf,L"\\wb-bar.exe");
    return launch(bar,L" --shell",flags,pi);
}

#ifndef LOGIN_TEST
static int explorer_ready(void) {
    HWND shell=GetShellWindow();
    return shell&&FindWindowW(L"Shell_TrayWnd",NULL)&&
        SendMessageTimeoutW(shell,WM_NULL,0,0,SMTO_ABORTIFHUNG,500,NULL);
}
static int restore(void) {
    if(GetSystemMetrics(SM_SHUTTINGDOWN)||explorer_ready()) return 0;
    WCHAR path[MAX_PATH];
    UINT n=GetWindowsDirectoryW(path,MAX_PATH);
    if(!n||n+14>=MAX_PATH) return 2;
    wcscat(path,L"\\explorer.exe");
    PROCESS_INFORMATION pi={0};
    if(!launch(path,L"",0,&pi)) return 3;
    CloseHandle(pi.hProcess);
    for(int i=0;i<100;i++) {
        if(explorer_ready()) return 0;
        Sleep(100);
    }
    return 4;
}
// Independent from both the guardian and the host. Never switch away
// from a secure desktop or an unrelated desktop.
static int rescue(void) {
    WCHAR name[80];
    DWORD bytes;
    HDESK input=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    if(!input) return 5;
    int known=GetUserObjectInformationW(input,UOI_NAME,name,sizeof(name),&bytes);
    CloseDesktop(input);
    if(!known) return 5;
    if(!_wcsicmp(name,L"WinBloodTrial")) {
        HDESK home=OpenDesktopW(L"Default",0,FALSE,DESKTOP_SWITCHDESKTOP);
        if(!home) return 5;
        int ok=SwitchDesktop(home);
        CloseDesktop(home);
        if(!ok) return 5;
        // Let a surviving switcher release and rebind its hotkeys.
        HANDLE park=OpenEventW(EVENT_MODIFY_STATE,FALSE,L"Local\\WinBloodPark");
        if(park) { SetEvent(park); CloseHandle(park); }
        return 0;
    }
    if(_wcsicmp(name,L"Default")||!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),
        UOI_NAME,name,sizeof(name),&bytes)||_wcsicmp(name,L"Default")) return 5;
    return restore();
}
int WINAPI wWinMain(HINSTANCE inst,HINSTANCE prev,PWSTR args,int show) {
    if(!wcscmp(args,L"--restore-explorer")) return rescue();
    WCHAR self[1024],desktop[80];
    DWORD n=GetModuleFileNameW(NULL,self,ARRAYSIZE(self)),bytes;
    if(!n||n>=ARRAYSIZE(self)||!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),
        UOI_NAME,desktop,sizeof(desktop),&bytes)||_wcsicmp(desktop,L"Default")) return 1;
    if(wcscmp(args,L"--sign-in-once")) return 1;
    HKEY key;
    PROCESS_INFORMATION pi={0};
    if(!RegOpenKeyExW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon",
        0,KEY_QUERY_VALUE|KEY_SET_VALUE,&key)) {
        int started=start_trial(key,self,0,&pi);
        RegCloseKey(key);
        if(started) {
            WaitForSingleObject(pi.hProcess,INFINITE);
            CloseHandle(pi.hProcess);
            // Allow the existing guardian/host handoff to finish first.
            for(int i=0;i<50&&!GetSystemMetrics(SM_SHUTTINGDOWN);i++) {
                if(explorer_ready()) return 0;
                Sleep(100);
            }
        }
    }
    return restore();
}
#endif
