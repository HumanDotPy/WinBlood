// Exercise the host on its inherited desktop. Never change the input desktop.
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
static HWND await_host(DWORD previous) {
    for(int i=0;i<200;i++) {
        DWORD pid=0;
        HWND h=FindWindowW(L"WinBloodControl",NULL);
        GetWindowThreadProcessId(h,&pid);
        if(h&&pid!=previous&&FindWindowW(L"Shell_TrayWnd",NULL)&&
            SendMessageTimeoutW(h,WM_NULL,0,0,SMTO_ABORTIFHUNG,500,NULL)) return h;
        Sleep(100);
    }
    return NULL;
}
int wmain(int argc,WCHAR **argv) {
    WCHAR desktop[80],key[128],cmd[1400];
    if(argc!=2) return 1;
    swprintf(desktop,80,L"WinBloodShellTest_%lu",GetCurrentProcessId());
    HDESK d=CreateDesktopW(desktop,NULL,NULL,0,GENERIC_ALL,NULL);
    if(!d||!SetThreadDesktop(d)||FindWindowW(L"Shell_TrayWnd",NULL)) return 2;
    swprintf(key,128,L"Local\\%ls_Handoff",desktop);
    HANDLE handoff=CreateEventW(NULL,FALSE,FALSE,key);
    HANDLE job=CreateJobObjectW(NULL,NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits={0};
    limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if(!handoff||!job||!SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits))) return 3;
    for(int round=0;round<3;round++) {
        STARTUPINFOW si={.cb=sizeof(si),.lpDesktop=desktop};
        PROCESS_INFORMATION pi={0};
        swprintf(cmd,1400,L"\"%ls\" --shell-test",argv[1]);
        if(!CreateProcessW(argv[1],cmd,NULL,NULL,FALSE,CREATE_SUSPENDED,NULL,NULL,&si,&pi)) return 4;
        if(!AssignProcessToJobObject(job,pi.hProcess)) { TerminateProcess(pi.hProcess,1); return 5; }
        ResumeThread(pi.hThread); CloseHandle(pi.hThread);
        HWND host=await_host(0);
        if(!host) return 6;
        if(round==0) {
            SendMessageW(host,WM_ENDSESSION,FALSE,0);
            PostMessageW(host,WM_HOTKEY,2,0);
            int i;
            for(i=0;i<50&&!IsWindowVisible(FindWindowW(L"WinBloodStart",NULL));i++) Sleep(100);
            if(i==50) return 7;
            PostMessageW(host,WM_HOTKEY,1,0);
        } else if(round==1) {
            if(!TerminateProcess(pi.hProcess,1)) return 8;
        } else for(int loss=0;loss<4;loss++) {
            DWORD pid=0;
            GetWindowThreadProcessId(host,&pid);
            HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|PROCESS_TERMINATE|SYNCHRONIZE,FALSE,pid);
            if(!process) return 9;
            BOOL member=FALSE;
            if(!IsProcessInJob(process,job,&member)||!member||!TerminateProcess(process,1)||
                WaitForSingleObject(process,5000)!=WAIT_OBJECT_0) return 10;
            CloseHandle(process);
            if(loss<3) {
                if(WaitForSingleObject(handoff,0)!=WAIT_TIMEOUT||!(host=await_host(pid))) return 11;
            }
        }
        if(WaitForSingleObject(handoff,10000)!=WAIT_OBJECT_0||FindWindowW(L"Shell_TrayWnd",NULL)) return 12;
        if(WaitForSingleObject(pi.hProcess,5000)!=WAIT_OBJECT_0) return 13;
        DWORD exit_code=0;
        if(!GetExitCodeProcess(pi.hProcess,&exit_code)||exit_code!=(round==0?0:round==1?1:8)) return 14;
        CloseHandle(pi.hProcess);
        printf("Primary desktop handoff passed after %s\n",round==0?"Return":round==1?"guardian loss":"four host failures");
    }
    CloseHandle(job); CloseHandle(handoff);
    return 0;
}
