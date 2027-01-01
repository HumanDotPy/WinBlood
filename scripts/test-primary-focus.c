// Launch from WinBlood Start inside a disposable primary-shell session only.
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <stdio.h>
#pragma comment(lib,"user32.lib")
#pragma comment(lib,"shell32.lib")
#pragma comment(lib,"dwmapi.lib")

static void pump(DWORD ms) {
    ULONGLONG end=GetTickCount64()+ms;
    while(GetTickCount64()<end) {
        MSG m;
        while(PeekMessage(&m,NULL,0,0,PM_REMOVE)) DispatchMessage(&m);
        Sleep(10);
    }
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE prev,PWSTR args,int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HWND rail=FindWindow(L"Shell_TrayWnd",L"WinBlood Taskbar");
    if(!rail||!FindWindow(L"WinBloodControl",NULL)) return 1;
    FILE *log=NULL;
    if(_wfopen_s(&log,L"focus-result.txt",L"w")) return 2;
    WNDCLASS wc={.lpfnWndProc=DefWindowProc,.hInstance=instance,
        .hbrBackground=(HBRUSH)(COLOR_WINDOW+1),.lpszClassName=L"WinBloodFocusProbe"};
    if(!RegisterClass(&wc)) return 3;
    HWND app=CreateWindow(wc.lpszClassName,L"WinBlood focus probe",WS_OVERLAPPEDWINDOW,
        40,40,600,400,NULL,NULL,instance,NULL);
    if(!app) return 4;
    ShowWindow(app,SW_MAXIMIZE);
    pump(2600);
    RECT frame,bar;
    if(!GetWindowRect(rail,&bar)||FAILED(DwmGetWindowAttribute(app,DWMWA_EXTENDED_FRAME_BOUNDS,&frame,sizeof(frame)))) return 5;
    int gap=bar.top-frame.bottom;
    fprintf(log,"Maximized gap %d px at %u DPI\n",gap,GetDpiForWindow(app));
    fflush(log);
    ShowWindow(app,SW_RESTORE);
    SetWindowLongPtr(app,GWL_STYLE,WS_POPUP|WS_VISIBLE);
    SetWindowPos(app,HWND_TOP,0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN),SWP_FRAMECHANGED);
    pump(1400);
    NOTIFYICONDATA n={.cbSize=sizeof(n),.hWnd=app,.uID=7,.uFlags=NIF_ICON,
                      .hIcon=LoadIcon(NULL,IDI_APPLICATION)};
    int added=Shell_NotifyIcon(NIM_ADD,&n);
    n.uFlags=NIF_INFO;
    wcscpy_s(n.szInfo,ARRAYSIZE(n.szInfo),L"Fullscreen suppression test");
    int sent=added&&Shell_NotifyIcon(NIM_MODIFY,&n);
    int lost=0,visible=0,banner=0;
    for(int i=0;i<100;i++) {
        pump(50);
        if(GetForegroundWindow()!=app) lost++;
        if(IsWindowVisible(rail)) visible++;
        if(IsWindowVisible(FindWindow(L"WinBloodBanner",NULL))) banner++;
    }
    if(added) Shell_NotifyIcon(NIM_DELETE,&n);
    DestroyWindow(app);
    pump(1400);
    int restored=IsWindowVisible(rail);
    int ok=!gap&&sent&&!lost&&!visible&&!banner&&restored;
    fprintf(log,"Notification sent %d, focus losses %d, rail visible %d, banners %d, restored %d: %s\n",
        sent,lost,visible,banner,restored,ok?"PASS":"FAIL");
    fclose(log);
    return ok?0:6;
}
