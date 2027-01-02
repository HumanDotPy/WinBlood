// Minimal one-login bootstrap. No Blood runtime, shell UI or companion DLLs.
// Consume the exact registration durably before loading any desktop code, and
// restore Explorer independently if wb-bar fails to start, exits, or hangs.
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

// The guardian signals only after its own host answers a bounded UI probe.
// A responsive unrelated window must never keep a frozen guardian alive.
static int monitor_bar_process(HANDLE proc,DWORD bar_pid,DWORD startup_ms,DWORD hang_ms) {
    WCHAR channel[80];
    swprintf(channel,ARRAYSIZE(channel),L"Local\\WinBloodPulse_%lu",bar_pid);
    HANDLE waits[]={proc,NULL};
    ULONGLONG deadline=GetTickCount64()+startup_ms;
    int ready=0,result=0;
    for(;;) {
        if(!waits[1]) waits[1]=OpenEventW(SYNCHRONIZE,FALSE,channel);
        DWORD w=WaitForMultipleObjects(waits[1]?2:1,waits,FALSE,waits[1]?500:100);
        if(w==WAIT_OBJECT_0||GetSystemMetrics(SM_SHUTTINGDOWN)) break;
        if(w==WAIT_OBJECT_0+1) {
            ready=1;
            deadline=GetTickCount64()+hang_ms;
        } else if(w==WAIT_FAILED||GetTickCount64()>=deadline) {
            result=ready?2:1;
            TerminateProcess(proc,0xDEAD0000u+result);
            WaitForSingleObject(proc,3000);
            break;
        }
    }
    if(waits[1]) CloseHandle(waits[1]);
    return result;
}

#ifndef LOGIN_TEST
static int explorer_ready(void) {
    HWND shell=GetShellWindow();
    return shell&&FindWindowW(L"Shell_TrayWnd",NULL)&&
        SendMessageTimeoutW(shell,WM_NULL,0,0,SMTO_ABORTIFHUNG,500,NULL);
}
static void signal_park(void) {
    HANDLE park=OpenEventW(EVENT_MODIFY_STATE,FALSE,L"Local\\WinBloodPark");
    if(park) { SetEvent(park); CloseHandle(park); }
}
static void clear_winblood_shell_override(void) {
    HKEY key=NULL;
    if(!RegOpenKeyExW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon",
        0,KEY_QUERY_VALUE|KEY_SET_VALUE,&key)) {
        release_any_winblood_login(key);
        RegCloseKey(key);
    }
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
// from a secure desktop or an unrelated desktop. Also clears any stuck
// WinBlood --sign-in-once registration and ensures Explorer is running.
static int rescue(void) {
    clear_winblood_shell_override();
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
        signal_park();
        Sleep(250);
        return restore();
    }
    if(_wcsicmp(name,L"Default")||!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),
        UOI_NAME,name,sizeof(name),&bytes)||_wcsicmp(name,L"Default")) return 5;
    signal_park();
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
            monitor_bar_process(pi.hProcess,pi.dwProcessId,25000,12000);
            CloseHandle(pi.hProcess);
            // Even on timeout the surviving host observes guardian loss and
            // starts Explorer. Give that handoff the same grace period to avoid
            // opening a second Explorer window on top of the recovered desktop.
            for(int i=0;i<50&&!GetSystemMetrics(SM_SHUTTINGDOWN);i++) {
                if(explorer_ready()) return 0;
                Sleep(100);
            }
        }
    }
    return restore();
}
#endif
