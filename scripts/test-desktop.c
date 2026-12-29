// Run in its own console process. Never switch input desktops. All children
// are scoped to this disposable desktop and a kill-on-close test job.
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>
#pragma comment(lib,"dwmapi.lib")
#pragma comment(lib,"shell32.lib")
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
// Move the actual companion across the attached monitors and measure the
// composed frame, independently of the shell's placement calculations.
static BOOL CALLBACK check_monitor(HMONITOR monitor,HDC dc,LPRECT area,LPARAM param) {
    HWND app=(HWND)param,rail=NULL;
    while((rail=FindWindowExW(NULL,rail,NULL,L"WinBlood Taskbar"))) {
        if(MonitorFromWindow(rail,MONITOR_DEFAULTTONULL)==monitor) break;
    }
    RECT bar,frame;
    if(!rail||!GetWindowRect(rail,&bar)||bar.bottom!=area->bottom) return FALSE;
    ShowWindow(app,SW_RESTORE);
    if(!SetWindowPos(app,NULL,area->left+10,area->top+10,area->right-area->left-20,
        bar.top-area->top-20,SWP_NOACTIVATE|SWP_NOZORDER)) return FALSE;
    ShowWindow(app,SW_MAXIMIZE);
    int stable=0,gap=INT_MAX;
    for(int i=0;i<60&&stable<4;i++) {
        Sleep(50);
        if(FAILED(DwmGetWindowAttribute(app,DWMWA_EXTENDED_FRAME_BOUNDS,&frame,sizeof(frame)))&&
            !GetWindowRect(app,&frame)) return FALSE;
        gap=bar.top-frame.bottom;
        if(!gap&&IsZoomed(app)&&MonitorFromWindow(app,MONITOR_DEFAULTTONULL)==monitor&&
           GetDpiForWindow(app)==GetDpiForWindow(rail)) stable++;
        else stable=0;
    }
    printf("Monitor (%ld,%ld) DPI %u app %u gap %d px\n",area->left,area->top,
        GetDpiForWindow(rail),GetDpiForWindow(app),gap);
    ShowWindow(app,SW_RESTORE);
    return stable==4;
}
static BOOL CALLBACK check_search_monitor(HMONITOR monitor,HDC dc,LPRECT area,LPARAM param) {
    HWND search=(HWND)param,rail=NULL;
    while((rail=FindWindowExW(NULL,rail,NULL,L"WinBlood Taskbar"))) {
        if(MonitorFromWindow(rail,MONITOR_DEFAULTTONULL)==monitor) break;
    }
    RECT bar,sr,er,cr;
    if(!rail||!GetWindowRect(rail,&bar)) return FALSE;
    UINT rdpi=GetDpiForWindow(rail);
    int mw=area->right-area->left,mh=bar.top-area->top;
    int w=MulDiv(820,(int)rdpi,96),h=MulDiv(600,(int)rdpi,96);
    if(w>mw-16) w=mw-16;
    if(h>mh-16) h=mh-16;
    SetWindowPos(search,HWND_TOPMOST,area->left+(mw-w)/2,area->top+(mh-h)/4,w,h,SWP_NOACTIVATE);
    int ok=0;
    for(int i=0;i<40;i++) {
        Sleep(40);
        if(!GetWindowRect(search,&sr)||!GetClientRect(search,&cr)) continue;
        HWND sedit=FindWindowExW(search,NULL,L"EDIT",NULL);
        if(!sedit||!GetWindowRect(sedit,&er)) continue;
        UINT sdpi=GetDpiForWindow(search);
        if(sdpi==rdpi&&sr.left>=area->left&&sr.right<=area->right&&
           sr.top>=area->top&&sr.bottom<=bar.top&&
           er.left>=sr.left&&er.right<=sr.right&&er.bottom<=sr.bottom) {
            printf("Search Monitor (%ld,%ld) DPI %u popup %u rect %ldx%ld OK\n",
                area->left,area->top,rdpi,sdpi,sr.right-sr.left,sr.bottom-sr.top);
            ok=1;
            break;
        }
    }
    return ok;
}
static int check_start_all_monitors(HWND controller) {
    LRESULT count=SendMessageW(controller,WM_APP+96,(WPARAM)-1,0);
    if(count<1) return 0;
    for(LRESULT idx=0;idx<count;idx++) {
        if(!SendMessageW(controller,WM_APP+96,(WPARAM)idx,0)) return 0;
        HWND menu=await_window(L"WinBloodStart");
        if(!menu) return 0;
        Sleep(80);
        RECT mr,br;
        if(!GetWindowRect(menu,&mr)) return 0;
        HMONITOR mon=MonitorFromWindow(menu,MONITOR_DEFAULTTONULL);
        MONITORINFO mi={sizeof(mi)};
        if(!mon||!GetMonitorInfoW(mon,&mi)) return 0;
        HWND rail=NULL;
        while((rail=FindWindowExW(NULL,rail,NULL,L"WinBlood Taskbar"))) {
            if(MonitorFromWindow(rail,MONITOR_DEFAULTTONULL)==mon) break;
        }
        if(!rail||!GetWindowRect(rail,&br)) return 0;
        UINT rdpi=GetDpiForWindow(rail),mdpi=GetDpiForWindow(menu);
        HWND medit=FindWindowExW(menu,NULL,L"EDIT",NULL);
        RECT er;
        if(!medit||!GetWindowRect(medit,&er)) return 0;
        printf("Start Display %lld (%ld,%ld) DPI %u menu %u rect %ldx%ld\n",
            (long long)idx,mi.rcMonitor.left,mi.rcMonitor.top,rdpi,mdpi,
            mr.right-mr.left,mr.bottom-mr.top);
        if(mdpi!=rdpi||mr.left<mi.rcMonitor.left||mr.right>mi.rcMonitor.right||
           mr.top<mi.rcMonitor.top||mr.bottom>br.top||
           er.left<mr.left||er.right>mr.right||er.bottom>mr.bottom) return 0;
        ShowWindowAsync(menu,SW_HIDE);
        for(int i=0;i<30&&IsWindowVisible(menu);i++) Sleep(30);
    }
    return 1;
}
int wmain(int argc,WCHAR **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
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
    HWND source=CreateWindowW(L"STATIC",L"Notice fixture",WS_POPUP,0,0,1,1,NULL,NULL,NULL,NULL);
    NOTIFYICONDATAW notice={.cbSize=sizeof(notice),.hWnd=source,.uID=202,.uFlags=NIF_MESSAGE|NIF_INFO|NIF_TIP|NIF_ICON,
        .uCallbackMessage=WM_APP+10,.hIcon=LoadIconW(NULL,MAKEINTRESOURCEW(32512))};
    wcscpy(notice.szTip,L"WinBlood Files");
    wcscpy(notice.szInfoTitle,L"WinBlood Files");
    wcscpy(notice.szInfo,L"Two files copied to Documents.");
    if(!source||!Shell_NotifyIconW(NIM_ADD,&notice)) return error(19);
    HWND banner=await_window(L"WinBloodBanner");
    MSG msg;
    if(!banner||!PeekMessageW(&msg,source,WM_APP+10,WM_APP+10,PM_REMOVE)||msg.wParam!=202||
       msg.lParam!=NIN_BALLOONSHOW) return error(20);
    if(argc>2&&!capture(banner,L"banner.bmp")) return error(21);
    notice.uID=203;
    wcscpy(notice.szInfo,L"Second queued notification.");
    if(!Shell_NotifyIconW(NIM_ADD,&notice)) return error(22);
    SendMessageW(banner,WM_LBUTTONUP,0,MAKELPARAM(10,50));
    if(!PeekMessageW(&msg,source,WM_APP+10,WM_APP+10,PM_REMOVE)||msg.wParam!=202||msg.lParam!=NIN_BALLOONUSERCLICK||
       !PeekMessageW(&msg,source,WM_APP+10,WM_APP+10,PM_REMOVE)||msg.wParam!=203||msg.lParam!=NIN_BALLOONSHOW) return error(23);
    SendMessageW(banner,WM_TIMER,1,0);
    if(IsWindowVisible(banner)||!PeekMessageW(&msg,source,WM_APP+10,WM_APP+10,PM_REMOVE)||
       msg.wParam!=203||msg.lParam!=NIN_BALLOONTIMEOUT) return error(24);
    if(!Shell_NotifyIconW(NIM_DELETE,&notice)) return error(25);
    notice.uID=202;
    if(!Shell_NotifyIconW(NIM_DELETE,&notice)) return error(26);
    DestroyWindow(source);
    puts("Cross-process notification queue, click and timeout passed.");
    // A window in another desktop must not swallow this desktop's launch.
    HANDLE old_search=CreateMutexW(NULL,FALSE,L"Local\\ZrqUiPreviewMutex");
    HANDLE old_task=CreateMutexW(NULL,FALSE,L"Local\\ZrqGovTraySingleInstance_WinBloodDesktop");
    PostMessageW(controller,WM_HOTKEY,6,0);
    HWND search=await_window(L"ZrqFindPopupClass");
    if(!search) return error(27);
    ShowWindowAsync(search,SW_HIDE);
    for(int i=0;i<50&&IsWindowVisible(search);i++) Sleep(50);
    if(IsWindowVisible(search)) return error(28);
    PostMessageW(controller,WM_HOTKEY,6,0);
    if(await_window(L"ZrqFindPopupClass")!=search) return error(29);
    PostMessageW(search,WM_CLOSE,0,0);
    for(int i=0;i<50&&IsWindow(search);i++) Sleep(50);
    if(IsWindow(search)) return error(30);
    if(old_search) CloseHandle(old_search);
    puts("Search launched and reused its own window despite a different instance.");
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
    if(old_task) CloseHandle(old_task);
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
    if(!EnumDisplayMonitors(NULL,NULL,check_monitor,(LPARAM)files)) return error(36);
    if(!EnumDisplayMonitors(NULL,NULL,check_monitor,(LPARAM)task)) return error(37);
    if(!check_start_all_monitors(controller)) return error(38);
    HWND tray=FindWindowW(L"ZrqGovTrayWndClassV2",NULL);
    if(!tray||!PostMessageW(tray,WM_COMMAND,2002,0)) return error(31);
    search=await_window(L"ZrqFindPopupClass");
    if(!search) return error(32);
    if(!EnumDisplayMonitors(NULL,NULL,check_search_monitor,(LPARAM)search)) return error(39);
    DWORD search_pid=0;
    GetWindowThreadProcessId(search,&search_pid);
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,search_pid);
    WCHAR path[2048],expected[2048];DWORD cap=2048;
    if(!process||!QueryFullProcessImageNameW(process,0,path,&cap)) return error(33);
    CloseHandle(process);
    if(!GetFullPathNameW(argv[1],2048,expected,NULL)) return error(34);
    wcscpy(wcsrchr(expected,'\\')+1,L"zrq-ui.exe");
    if(_wcsicmp(path,expected)) return error(35);
    PostMessageW(search,WM_CLOSE,0,0);
    puts("Task Manager tray command opened sibling Search on the private desktop.");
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
