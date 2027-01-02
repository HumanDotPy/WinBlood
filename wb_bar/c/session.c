// The guardian stays on the original desktop. Only a ready child on the
// dedicated desktop can be made interactive. Tests never call SwitchDesktop.
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
#include "signin.h"
#include "switcher.h"

static HDESK home,trial;
static HANDLE pulse,guard,ready,leave,enter_trial,park_trial;
static WCHAR name[80];
enum { PRIMARY=4, PRIMARY_TEST=5 };
static int mode,visible;
static int primary_mode(void) { return mode==PRIMARY||mode==PRIMARY_TEST; }
static int fault_test(void) { return mode>=1&&mode<=3; }
static DWORD child_pid;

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

// A timed-out guardian can be gone when the user unlocks. Recovery must
// still be possible from a surviving trial application or Task Manager.
static int return_from_trial(void) {
    if(!active(L"WinBloodTrial")) return 0;
    HDESK d=OpenDesktopW(L"Default",0,FALSE,DESKTOP_SWITCHDESKTOP);
    if(!d) return 0;
    int ok=active(L"WinBloodTrial")&&SwitchDesktop(d);
    CloseDesktop(d);
    return ok;
}

int32_t wb_bar_back(void) {
    HANDLE h=OpenEventW(EVENT_MODIFY_STATE,FALSE,stop_name);
    if(!h) return return_from_trial()?0:-1;
    BOOL ok=SetEvent(h);
    CloseHandle(h);
    return ok?0:-1;
}

// Run only on an unoccupied desktop. The test driver supplies a separate
// desktop and observes the handoff without launching a second Explorer.
static int shell_desktop(const WCHAR *s) {
    if(mode==PRIMARY_TEST) return !wcsncmp(s,L"WinBloodShellTest_",18);
    return mode==PRIMARY&&!_wcsicmp(s,L"Default");
}
static int handoff(void) {
    WCHAR desktop[80],exe[MAX_PATH],cmd[MAX_PATH+4];
    if(!desktop_name(GetThreadDesktop(GetCurrentThreadId()),desktop)||!shell_desktop(desktop)) return 0;
    if(GetSystemMetrics(SM_SHUTTINGDOWN)||FindWindowW(L"Shell_TrayWnd",NULL)) return 1;
    if(mode==PRIMARY_TEST) {
        WCHAR key[128];
        swprintf(key,128,L"Local\\%ls_Handoff",desktop);
        HANDLE h=OpenEventW(EVENT_MODIFY_STATE,FALSE,key);
        if(!h) return 0;
        int sent=SetEvent(h); CloseHandle(h);
        return sent;
    }
    DWORD n=GetWindowsDirectoryW(exe,MAX_PATH);
    if(!n||n+14>=MAX_PATH) return 0;
    wcscat(exe,L"\\explorer.exe");
    swprintf(cmd,ARRAYSIZE(cmd),L"\"%ls\"",exe);
    STARTUPINFOW si={.cb=sizeof(si),.lpDesktop=desktop};
    PROCESS_INFORMATION pi={0};
    if(!CreateProcessW(exe,cmd,NULL,NULL,FALSE,0,NULL,NULL,&si,&pi)) return 0;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return 1;
}

static int release_override(void) {
    WCHAR exe[1024];
    DWORD n=GetModuleFileNameW(NULL,exe,ARRAYSIZE(exe));
    HKEY key;
    if(!n||n>=ARRAYSIZE(exe)||RegOpenKeyExW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon",0,KEY_QUERY_VALUE|KEY_SET_VALUE,&key)) return 0;
    int ok=release_login(key,exe);
    RegCloseKey(key);
    return ok;
}

int32_t wb_bar_session_open(uint8_t test_mode) {
    mode=test_mode==6?PRIMARY:test_mode;
    home=GetThreadDesktop(GetCurrentThreadId());
    WCHAR origin[80]={0};
    if(!desktop_name(home,origin)) return -1;
    if(primary_mode()) {
        if(!shell_desktop(origin)) return -1;
        if(test_mode==6&&!release_override()) {
            if(!GetShellWindow()) handoff();
            return -1;
        }
        if(FindWindowW(L"Shell_TrayWnd",NULL)) return -1;
        if(mode==PRIMARY&&GetShellWindow()) return -1;
        WCHAR mutex[128];
        if(mode==PRIMARY) wcscpy(mutex,L"Local\\WinBloodDesktopGuardian");
        else swprintf(mutex,128,L"Local\\WinBloodDesktopGuardian_%ls",origin);
        guard=CreateMutexW(NULL,FALSE,mutex);
        if(!guard) { handoff(); return -1; }
        if(GetLastError()==ERROR_ALREADY_EXISTS) return -1;
        wcscpy(name,origin);
    } else if(!mode||mode==WB_SWITCHER) {
        if(!_wcsicmp(origin,L"WinBloodTrial")) return wb_bar_back()==0?1:-1;
        if(_wcsicmp(origin,L"Default")||!active(origin)) return -1;
        if(!mode&&signal_switch(WB_ENTER)) return 1;
        guard=CreateMutexW(NULL,FALSE,L"Local\\WinBloodDesktopGuardian");
        if(!guard||GetLastError()==ERROR_ALREADY_EXISTS) return -1;
        if(mode==WB_SWITCHER) {
            enter_trial=CreateEventW(NULL,FALSE,FALSE,WB_ENTER);
            park_trial=CreateEventW(NULL,FALSE,FALSE,WB_PARK);
            if(!enter_trial||!park_trial) return -1;
        }
        wcscpy(name,L"WinBloodTrial");
    } else swprintf(name,80,L"WinBloodTest_%lu",GetCurrentProcessId());
    trial=primary_mode()?home:CreateDesktopW(name,NULL,NULL,0,GENERIC_ALL,NULL);
    if(!trial) return -1;
    if(GetThreadDesktop(GetCurrentThreadId())!=home&&!SetThreadDesktop(home)) return -1;
    ready=handshake(GetCurrentProcessId(),TRUE);
    leave=CreateEventW(NULL,TRUE,FALSE,mode&&mode!=PRIMARY&&mode!=WB_SWITCHER?NULL:stop_name);
    if(!ready||!leave) { if(primary_mode()) handoff(); return -1; }
    if(mode==PRIMARY) {
        WCHAR channel[80];
        swprintf(channel,ARRAYSIZE(channel),L"Local\\WinBloodPulse_%lu",GetCurrentProcessId());
        pulse=CreateEventW(NULL,FALSE,FALSE,channel);
        if(!pulse) { handoff(); return -1; }
    }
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

static ULONGLONG rollback_deadline;
static int rollback(void) {
    if(!visible) return 1;
    // Do not steal focus from the lock screen, UAC, or another desktop.
    // Park, supervisor cleanup and session close share one bounded attempt.
    if(!rollback_deadline) rollback_deadline=GetTickCount64()+30000;
    while(!active(L"Default")) {
        if(active(name)&&SwitchDesktop(home)) break;
        if(GetTickCount64()>=rollback_deadline) { SetLastError(ERROR_TIMEOUT);return 0; }
        if(WaitForSingleObject(leave,250)==WAIT_OBJECT_0) {
            if(!active(name)&&!active(L"Default")) { SetLastError(ERROR_CANCELLED);return 0; }
            Sleep(100);
        }
    }
    rollback_deadline=0;
    visible=0;
    return 1;
}

// RegisterHotKey reserves the chord across desktops. Bind it only on the
// input side, and leave all other Windows shortcuts alone while parked.
static int switch_loop(HWND control,HANDLE child) {
    HANDLE waits[]={child,leave,enter_trial,park_trial};
    int result=1;
    if(!RegisterHotKey(NULL,1,WB_MODS,VK_BACK)) return -1;
    for(;;) {
        DWORD rc=MsgWaitForMultipleObjectsEx(4,waits,3000,QS_POSTMESSAGE|QS_HOTKEY,MWMO_INPUTAVAILABLE);
        if(rc==WAIT_OBJECT_0) {
            DWORD code;
            if(GetExitCodeProcess(child,&code)&&!code) result=0;
            break;
        }
        if(rc==WAIT_OBJECT_0+1) { result=0; break; }
        if(rc==WAIT_TIMEOUT) {
            if(!SendMessageTimeoutW(control,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,4000,NULL)) break;
            continue;
        }
        int enter=rc==WAIT_OBJECT_0+2;
        if(rc==WAIT_OBJECT_0+4) {
            MSG msg;
            while(PeekMessageW(&msg,NULL,0,0,PM_REMOVE)) {
                if(msg.message==WM_HOTKEY&&msg.wParam==1) enter=1;
                if(msg.message==WM_QUIT) SetEvent(leave);
            }
        } else if(rc==WAIT_FAILED) break;
        DWORD_PTR bound=0;
        if(enter&&!visible&&active(L"Default")) {
            UnregisterHotKey(NULL,1);
            if(!SendMessageTimeoutW(control,WB_KEYS,1,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&bound)||!bound) break;
            if(!active(L"Default")||!SwitchDesktop(trial)) break;
            visible=1;
        } else if(rc==WAIT_OBJECT_0+3&&visible) {
            if(!rollback()) { result=-1;break; }
            if(!SendMessageTimeoutW(control,WB_KEYS,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,2000,&bound)||
               !bound||!RegisterHotKey(NULL,1,WB_MODS,VK_BACK)) break;
        }
    }
    UnregisterHotKey(NULL,1);
    return result;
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
    int result=fault_test()?-1:1;
    HWND control=NULL;
    if(wait==WAIT_OBJECT_0+2) {
        child_pid=pi.dwProcessId;
        EnumDesktopWindows(trial,find_control,(LPARAM)&control);
        DWORD pid=0;
        if(control) GetWindowThreadProcessId(control,&pid);
        if(pid!=pi.dwProcessId||!SendMessageTimeoutW(control,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,4000,NULL)) goto done;
        if(pulse) SetEvent(pulse);
        if(mode==WB_SWITCHER) { result=switch_loop(control,pi.hProcess); goto done; }
        int simulate_hang=mode==3&&!attempt;
        if(simulate_hang) {
            if(!PostMessageW(control,WM_APP+97,0,0)) goto done;
        } else if(fault_test()) {
            // A real process loss, followed by a fresh desktop host or breaker.
            if(mode==2||!attempt) {
                if(TerminateProcess(pi.hProcess,0xC0000005)&&WaitForSingleObject(pi.hProcess,3000)==WAIT_OBJECT_0) result=1;
                goto done;
            }
            PostMessageW(control,WM_CLOSE,0,0);
        } else if(!primary_mode()) {
            if(!active(L"Default")||!SwitchDesktop(trial)) { result=-1; goto done; }
            visible=1;
        }
        for(;;) {
            wait=WaitForMultipleObjects(2,waits,FALSE,fault_test()&&!simulate_hang?6000:3000);
            if(wait==WAIT_OBJECT_0) {
                DWORD code=1;
                if(GetExitCodeProcess(pi.hProcess,&code)&&code==0) result=0;
                break;
            }
            if(wait==WAIT_OBJECT_0+1) { result=0; break; }
            if((fault_test()&&!simulate_hang)||wait!=WAIT_TIMEOUT) break;
            if(!SendMessageTimeoutW(control,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,4000,NULL)) {
                if(simulate_hang&&WaitForSingleObject(pi.hProcess,0)==WAIT_TIMEOUT) result=1;
                break;
            }
            if(pulse) SetEvent(pulse);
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
    if(enter_trial) CloseHandle(enter_trial);
    if(park_trial) CloseHandle(park_trial);
    if(pulse) CloseHandle(pulse);
    CloseHandle(leave);
    CloseHandle(ready);
    if(primary_mode()) { if(!handoff()) ok=0; }
    else if(!CloseDesktop(trial)) ok=0;
    if(guard) CloseHandle(guard);
    return ok?0:-1;
}

static HANDLE supervisor;
static int interactive;
int wb_attach(DWORD parent,int test_mode) {
    WCHAR expected[80],actual[80];
    mode=test_mode;
    if(primary_mode()) {
        if(!desktop_name(GetThreadDesktop(GetCurrentThreadId()),expected)||!shell_desktop(expected)) return 0;
    } else if(test_mode&&mode!=WB_SWITCHER) swprintf(expected,80,L"WinBloodTest_%lu",parent);
    else wcscpy(expected,L"WinBloodTrial");
    if(!desktop_name(GetThreadDesktop(GetCurrentThreadId()),actual)||wcscmp(expected,actual)) return 0;
    supervisor=OpenProcess(SYNCHRONIZE,FALSE,parent);
    interactive=!test_mode||mode==WB_SWITCHER;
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
    if(interactive) return_from_trial();
    if(primary_mode()&&WaitForSingleObject(supervisor,0)==WAIT_OBJECT_0) handoff();
    CloseHandle(supervisor);
}
