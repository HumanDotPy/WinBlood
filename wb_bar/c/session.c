// The guardian stays on the original desktop. Only a ready child on the
// dedicated desktop can be made interactive. Tests never call SwitchDesktop.
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

static HDESK home,trial;
static HANDLE guard,ready,leave;
static WCHAR name[80];
static int mode,visible;
static DWORD child_pid;
static const WCHAR stop_name[]=L"Local\\WinBloodDesktopReturn";

static int desktop_name(HDESK d,WCHAR *s) {
    DWORD n=0;
    return GetUserObjectInformationW(d,UOI_NAME,s,80*sizeof(WCHAR),&n);
}

static int active(const WCHAR *expected) {
    WCHAR current[80];
    HDESK d=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    if(!d) return 0;
    int ok=desktop_name(d,current)&&!_wcsicmp(current,expected);
    CloseDesktop(d);
    return ok;
}

static HANDLE handshake(DWORD pid,BOOL create) {
    WCHAR key[96];
    swprintf(key,96,L"Local\\WinBloodDesktopReady_%lu",pid);
    return create?CreateEventW(NULL,FALSE,FALSE,key):OpenEventW(EVENT_MODIFY_STATE,FALSE,key);
}

int32_t wb_bar_back(void) {
    HANDLE h=OpenEventW(EVENT_MODIFY_STATE,FALSE,stop_name);
    if(!h) return -1;
    BOOL ok=SetEvent(h);
    CloseHandle(h);
    return ok?0:-1;
}

int32_t wb_bar_session_open(uint8_t test_mode) {
    mode=test_mode;
    home=GetThreadDesktop(GetCurrentThreadId());
    WCHAR origin[80]={0};
    if(!desktop_name(home,origin)) return -1;
    if(!mode) {
        if(!_wcsicmp(origin,L"WinBloodTrial")) return wb_bar_back()==0?1:-1;
        if(_wcsicmp(origin,L"Default")||!active(origin)) return -1;
        guard=CreateMutexW(NULL,FALSE,L"Local\\WinBloodDesktopGuardian");
        if(!guard||GetLastError()==ERROR_ALREADY_EXISTS) return -1;
        wcscpy(name,L"WinBloodTrial");
    } else swprintf(name,80,L"WinBloodTest_%lu",GetCurrentProcessId());
    trial=CreateDesktopW(name,NULL,NULL,0,GENERIC_ALL,NULL);
    if(!trial) return -1;
    if(GetThreadDesktop(GetCurrentThreadId())!=home&&!SetThreadDesktop(home)) return -1;
    ready=handshake(GetCurrentProcessId(),TRUE);
    leave=CreateEventW(NULL,TRUE,FALSE,mode?NULL:stop_name);
    if(!ready||!leave) return -1;
    ResetEvent(leave);
    return 0;
}

static BOOL CALLBACK find_control(HWND h,LPARAM data) {
    WCHAR cls[64];
    DWORD owner=0;
    GetWindowThreadProcessId(h,&owner);
    if(owner==child_pid&&GetClassNameW(h,cls,64)&&!wcscmp(cls,L"WinBloodControl")) {
        *(HWND*)data=h;
        return FALSE;
    }
    return TRUE;
}

static int rollback(void) {
    if(!visible) return 1;
    // Do not steal focus from the lock screen, UAC, or another desktop.
    // If the host failed during a secure transition, retain both desktop
    // handles until the user's input desktop becomes available again.
    while(!active(L"Default")) {
        if(active(name)&&SwitchDesktop(home)) break;
        Sleep(1000);
    }
    visible=0;
    return 1;
}

int32_t wb_bar_session_run(uint32_t attempt,uint64_t *elapsed,size_t len) {
    WCHAR exe[1024],cmd[1152];
    DWORD n=GetModuleFileNameW(NULL,exe,1024);
    if(!n||n>=1024||!len) return -1;
    *elapsed=0;
    ResetEvent(ready);
    swprintf(cmd,1152,L"\"%ls\" --host %lu %d",exe,GetCurrentProcessId(),mode);
    STARTUPINFOW si={.cb=sizeof(si),.lpDesktop=name};
    PROCESS_INFORMATION pi={0};
    ULONGLONG start=GetTickCount64();
    if(!CreateProcessW(exe,cmd,NULL,NULL,FALSE,0,NULL,NULL,&si,&pi)) return -1;
    CloseHandle(pi.hThread);
    HANDLE waits[]={pi.hProcess,leave,ready};
    DWORD wait=WaitForMultipleObjects(3,waits,FALSE,20000);
    int result=mode?-1:1;
    HWND control=NULL;
    if(wait==WAIT_OBJECT_0+2) {
        child_pid=pi.dwProcessId;
        EnumDesktopWindows(trial,find_control,(LPARAM)&control);
        DWORD pid=0;
        if(control) GetWindowThreadProcessId(control,&pid);
        if(pid!=pi.dwProcessId||!SendMessageTimeoutW(control,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,4000,NULL)) goto done;
        int simulate_hang=mode==3&&!attempt;
        if(simulate_hang) {
            if(!PostMessageW(control,WM_APP+97,0,0)) goto done;
        } else if(mode) {
            // A real process loss, followed by a fresh desktop host or breaker.
            if(mode==2||!attempt) {
                if(TerminateProcess(pi.hProcess,0xC0000005)&&WaitForSingleObject(pi.hProcess,3000)==WAIT_OBJECT_0) result=1;
                goto done;
            }
            PostMessageW(control,WM_CLOSE,0,0);
        } else {
            if(!active(L"Default")||!SwitchDesktop(trial)) { result=-1; goto done; }
            visible=1;
        }
        for(;;) {
            wait=WaitForMultipleObjects(2,waits,FALSE,mode&&!simulate_hang?6000:3000);
            if(wait==WAIT_OBJECT_0) {
                DWORD code=1;
                if(GetExitCodeProcess(pi.hProcess,&code)&&code==0) result=0;
                break;
            }
            if(wait==WAIT_OBJECT_0+1) { result=0; break; }
            if((mode&&!simulate_hang)||wait!=WAIT_TIMEOUT) break;
            if(!SendMessageTimeoutW(control,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,4000,NULL)) {
                if(simulate_hang&&WaitForSingleObject(pi.hProcess,0)==WAIT_TIMEOUT) result=1;
                break;
            }
            if(simulate_hang) break;
        }
    } else if(wait==WAIT_OBJECT_0+1) result=0;
done:
    *elapsed=GetTickCount64()-start;
    if(!rollback()) result=-1;
    if(control&&WaitForSingleObject(pi.hProcess,0)==WAIT_TIMEOUT&&IsWindow(control)) PostMessageW(control,WM_CLOSE,0,0);
    if(WaitForSingleObject(pi.hProcess,1500)==WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess,1);
        WaitForSingleObject(pi.hProcess,2000);
    }
    CloseHandle(pi.hProcess);
    return result;
}

int32_t wb_bar_session_close(void) {
    int ok=rollback();
    CloseHandle(leave);
    CloseHandle(ready);
    if(guard) CloseHandle(guard);
    if(!CloseDesktop(trial)) ok=0;
    return ok?0:-1;
}

static HANDLE supervisor;
static int interactive;
int wb_attach(DWORD parent,int test_mode) {
    WCHAR expected[80],actual[80];
    if(test_mode) swprintf(expected,80,L"WinBloodTest_%lu",parent);
    else wcscpy(expected,L"WinBloodTrial");
    if(!desktop_name(GetThreadDesktop(GetCurrentThreadId()),actual)||wcscmp(expected,actual)) return 0;
    supervisor=OpenProcess(SYNCHRONIZE,FALSE,parent);
    interactive=!test_mode;
    return supervisor!=NULL;
}

int wb_ready(DWORD parent) {
    HANDLE h=handshake(parent,FALSE);
    if(!h) return 0;
    BOOL ok=SetEvent(h);
    CloseHandle(h);
    return ok;
}

HANDLE wb_guard_handle(void) { return supervisor; }
void wb_detach(void) {
    if(interactive&&active(L"WinBloodTrial")) {
        HDESK d=OpenDesktopW(L"Default",0,FALSE,DESKTOP_SWITCHDESKTOP);
        if(d) { SwitchDesktop(d); CloseDesktop(d); }
    }
    CloseHandle(supervisor);
}
