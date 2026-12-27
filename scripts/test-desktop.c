// Run in its own console process. Never switch input desktops. All children
// are scoped to this disposable desktop and a kill-on-close test job.
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <wchar.h>

static WCHAR desktop[80];
static HANDLE job;
static int error(int code) {
    fprintf(stderr,"Desktop test step %d failed (Win32 %lu)\n",code,GetLastError());
    return code;
}
static HWND await_window(const WCHAR *cls) {
    ULONGLONG limit=GetTickCount64()+12000;
    HWND h;
    do {
        h=FindWindowW(cls,NULL);
        if(h&&IsWindowVisible(h)) return h;
        Sleep(50);
    } while(GetTickCount64()<limit);
    return NULL;
}
static int capture(HWND h,const WCHAR *name) {
    RECT r;
    if(!GetClientRect(h,&r)||r.right<=0||r.bottom<=0) return 0;
    HDC dc=CreateCompatibleDC(NULL);
    BITMAPINFO bmi={.bmiHeader={sizeof(BITMAPINFOHEADER),r.right,-r.bottom,1,32,BI_RGB}};
    void *pixels=NULL;
    HBITMAP bitmap=CreateDIBSection(dc,&bmi,DIB_RGB_COLORS,&pixels,NULL,0);
    if(!bitmap) return 0;
    HGDIOBJ old=SelectObject(dc,bitmap);
    BOOL ok=PrintWindow(h,dc,PW_CLIENTONLY);
    GdiFlush();
    if(ok) {
        FILE *f=_wfopen(name,L"wb");
        if(!f) return 0;
        DWORD size=r.right*r.bottom*4;
        BITMAPFILEHEADER header={0x4d42,54+size,0,0,54};
        ok=fwrite(&header,14,1,f)&&fwrite(&bmi.bmiHeader,40,1,f)&&fwrite(pixels,size,1,f);
        fclose(f);
    }
    SelectObject(dc,old); DeleteObject(bitmap); DeleteDC(dc);
    return ok;
}
int wmain(int argc,WCHAR **argv) {
    if(argc<2) return 1;
    DWORD pid=GetCurrentProcessId();
    swprintf(desktop,80,L"WinBloodTest_%lu",pid);
    HDESK d=CreateDesktopW(desktop,NULL,NULL,0,GENERIC_ALL,NULL);
    if(!d||!SetThreadDesktop(d)||FindWindowW(L"Shell_TrayWnd",NULL)) return error(2);
    WCHAR key[96],cmd[1300];
    swprintf(key,96,L"Local\\WinBloodDesktopReady_%lu",pid);
    HANDLE ready=CreateEventW(NULL,FALSE,FALSE,key);
    job=CreateJobObjectW(NULL,NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits={0};
    limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if(!ready||!job||!SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits))) return error(3);
    STARTUPINFOW si={.cb=sizeof(si),.lpDesktop=desktop};
    PROCESS_INFORMATION pi={0};
    swprintf(cmd,1300,L"\"%ls\" --host %lu 1",argv[1],pid);
    if(!CreateProcessW(argv[1],cmd,NULL,NULL,FALSE,CREATE_SUSPENDED,NULL,NULL,&si,&pi)) return error(4);
    if(!AssignProcessToJobObject(job,pi.hProcess)) { TerminateProcess(pi.hProcess,1); return error(5); }
    ResumeThread(pi.hThread); CloseHandle(pi.hThread);
    HANDLE waits[]={ready,pi.hProcess};
    if(WaitForMultipleObjects(2,waits,FALSE,25000)!=WAIT_OBJECT_0) return error(6);
    HWND controller=FindWindowW(L"WinBloodControl",NULL),bar=FindWindowW(L"Shell_TrayWnd",NULL);
    if(!controller||!bar) return error(7);
    PostMessageW(controller,WM_HOTKEY,2,0);
    HWND menu=await_window(L"WinBloodStart");
    if(!menu) return error(8);
    HWND edit=FindWindowExW(menu,NULL,L"EDIT",NULL);
    if(!edit) return error(9);
    if(argc>2) {
        Sleep(150);
        if(!capture(menu,L"start.bmp")||!capture(bar,L"rail.bmp")||
           !capture(FindWindowW(L"WinBloodSurface",L"WinBlood Desktop"),L"desk.bmp")) return error(10);
    }
    SendMessageW(edit,WM_SETTEXT,0,(LPARAM)L"Files");
    PostMessageW(edit,WM_KEYDOWN,VK_RETURN,0);
    HWND files=await_window(L"WinBloodFilesClass");
    if(!files) return error(11);
    PostMessageW(controller,WM_HOTKEY,2,0);
    if(!await_window(L"WinBloodStart")) return error(12);
    SendMessageW(edit,WM_SETTEXT,0,(LPARAM)L"Manager Task");
    PostMessageW(edit,WM_KEYDOWN,VK_RETURN,0);
    HWND task=await_window(L"ZrqTaskManagerWndClassV2");
    if(!task) return error(13);
    LRESULT state=0;
    for(int i=0;i<60;i++) {
        Sleep(100);
        state=SendMessageW(controller,WM_APP+98,0,0);
        if(LOWORD(state)>=2&&HIWORD(state)>=1) break;
    }
    printf("Task windows %d, notification icons %d\n",LOWORD(state),HIWORD(state));
    if(LOWORD(state)<2||HIWORD(state)<1) return error(17);
    PostMessageW(controller,WM_HOTKEY,5,0);
    for(int i=0;i<60;i++) {
        Sleep(100);
        state=SendMessageW(controller,WM_APP+98,0,0);
        if(LOWORD(state)==3&&SendMessageW(controller,WM_APP+99,0,0)==2) break;
    }
    if(LOWORD(state)!=3||SendMessageW(controller,WM_APP+99,0,0)!=2) return error(18);
    puts("Two Files processes grouped, Task Manager kept separate.");
    if(argc>2&&!capture(bar,L"tasks.bmp")) return error(14);
    HWND f=NULL;
    while((f=FindWindowExW(NULL,f,L"WinBloodFilesClass",NULL))) PostMessageW(f,WM_CLOSE,0,0);
    PostMessageW(FindWindowW(L"ZrqGovTrayWndClassV2",NULL),WM_CLOSE,0,0);
    PostMessageW(controller,WM_HOTKEY,1,0);
    if(WaitForSingleObject(pi.hProcess,6000)!=WAIT_OBJECT_0) return error(15);
    DWORD rc=1;
    if(!GetExitCodeProcess(pi.hProcess,&rc)||rc||FindWindowW(L"Shell_TrayWnd",NULL)) return error(16);
    CloseHandle(pi.hProcess); CloseHandle(job); CloseHandle(ready);
    puts("Private desktop: Start launched Files and Task Manager. Return removed the trial taskbar.");
    return 0;
}
