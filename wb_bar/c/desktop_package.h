#pragma once
// Packaged activation can block for a minute when immersive Windows services
// are unavailable. Keep COM and its error dialog off the taskbar thread.
static HRESULT request_package(const WCHAR *id) {
    WCHAR exe[1024],args[384];
    DWORD n=GetModuleFileNameW(NULL,exe,ARRAYSIZE(exe));
    if(!n||n>=ARRAYSIZE(exe)||!*id||wcspbrk(id,L"\"\\\r\n")) return E_INVALIDARG;
    if(FAILED(StringCchPrintfW(args,ARRAYSIZE(args),L"--open-package %lu \"%ls\"",GetCurrentProcessId(),id)))
        return E_INVALIDARG;
    return spawn(exe,args)?S_OK:E_FAIL;
}

static int is_host(DWORD pid) {
    DWORD owner=0;
    HWND h=FindWindowW(L"WinBloodControl",NULL);
    return h&&GetWindowThreadProcessId(h,&owner)&&owner==pid;
}

// EnumDesktopWindows walks this helper's desktop. A UWP top level can belong to
// ApplicationFrameHost while its child belongs to the activation PID.
typedef struct { DWORD pid; HWND found; const WCHAR *id; HWND prior; } PackageView;

// Single-instance apps can hand activation to a different process. Accept
// only an exact package app identity, never the window title or exe name.
static int package_owner(DWORD pid,const PackageView *view,HWND frame) {
    if(!pid) return 0;
    if(pid==view->pid) return 1;
    if(view->prior&&frame!=GetForegroundWindow()) return 0;
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!process) return 0;
    WCHAR actual[APPLICATION_USER_MODEL_ID_MAX_LENGTH+1];
    UINT32 size=ARRAYSIZE(actual);
    LONG status=GetApplicationUserModelId(process,&size,actual);
    CloseHandle(process);
    return status==ERROR_SUCCESS&&!_wcsicmp(actual,view->id);
}
static BOOL CALLBACK find_package_child(HWND h,LPARAM value) {
    PackageView *view=(PackageView*)value;
    DWORD pid=0;
    GetWindowThreadProcessId(h,&pid);
    if(!IsWindowVisible(h)||!package_owner(pid,view,GetAncestor(h,GA_ROOT))) return TRUE;
    view->found=h;
    return FALSE;
}
static BOOL CALLBACK find_package_frame(HWND h,LPARAM value) {
    PackageView *view=(PackageView*)value;
    DWORD pid=0,cloak=0;
    RECT rect;
    if(!IsWindowVisible(h)||IsIconic(h)||!GetWindowRect(h,&rect)||IsRectEmpty(&rect)||
       !MonitorFromRect(&rect,MONITOR_DEFAULTTONULL)) return TRUE;
    GetWindowThreadProcessId(h,&pid);
    if(!package_owner(pid,view,h)) {
        WCHAR cls[80];
        if(!GetClassNameW(h,cls,ARRAYSIZE(cls))||wcscmp(cls,L"ApplicationFrameWindow")) return TRUE;
        PackageView child=*view;
        EnumChildWindows(h,find_package_child,(LPARAM)&child);
        if(!child.found) return TRUE;
    }
    if(FAILED(DwmGetWindowAttribute(h,DWMWA_CLOAKED,&cloak,sizeof(cloak)))||cloak) return TRUE;
    view->found=h;
    return FALSE;
}
static HRESULT activate_visible(const WCHAR *id,DWORD host) {
    DWORD pid=0;
    HDESK desktop=GetThreadDesktop(GetCurrentThreadId());
    PackageView before={0,NULL,id,NULL};
    EnumDesktopWindows(desktop,find_package_frame,(LPARAM)&before);
    HRESULT hr=activate_with_pid(id,&pid);
    ULONGLONG deadline=GetTickCount64()+30000;
    while(is_host(host)) {
        PackageView view={SUCCEEDED(hr)?pid:0,NULL,id,before.found};
        EnumDesktopWindows(desktop,find_package_frame,(LPARAM)&view);
        if(view.found) return S_OK;
        if(FAILED(hr)) return hr;
        if(GetTickCount64()>=deadline) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        Sleep(250);
    }
    return HRESULT_FROM_WIN32(ERROR_CANCELLED);
}

// Some applications report successful activation while Explorer is still
// setting up its desktop. Retry only a persistently cloaked window in the
// returned process. Never duplicate a visible app or retry one the user closed.
static HRESULT retry_on_desktop(const WCHAR *id) {
    DWORD pid=0;
    HRESULT hr=activate_with_pid(id,&pid);
    if(FAILED(hr)||!pid) return hr;
    HWND hidden=NULL;
    int consecutive=0;
    for(int i=0;i<60;i++) {
        Sleep(250);
        HWND candidate=NULL;
        int remaining=2048;
        for(HWND w=GetTopWindow(NULL);w&&remaining--;w=GetWindow(w,GW_HWNDNEXT)) {
            DWORD owner=0,cloak=0;
            if(!GetWindowThreadProcessId(w,&owner)||owner!=pid||!IsWindowVisible(w)||
               GetWindow(w,GW_OWNER)||!GetWindowTextLengthW(w)||
               FAILED(DwmGetWindowAttribute(w,DWMWA_CLOAKED,&cloak,sizeof(cloak)))) continue;
            if(!cloak) return hr;
            candidate=w;
        }
        if(!candidate||candidate!=hidden) consecutive=0;
        hidden=candidate;
        if(hidden&&++consecutive>=20) {
            WCHAR target[320];
            hr=StringCchPrintfW(target,ARRAYSIZE(target),L"shell:AppsFolder\\%ls",id);
            return FAILED(hr)?hr:shell_open(target);
        }
    }
    return hr;
}

int32_t wb_bar_open_package(uint32_t host,const char *s,size_t len) {
    WCHAR id[256],message[640];
    if(!host||!is_host(host)||!len||len>1024||!convert(s,len,id,ARRAYSIZE(id))) return 2;
    HRESULT hr=CoInitializeEx(NULL,COINIT_APARTMENTTHREADED);
    if(FAILED(hr)) return 3;
    hr=activate_visible(id,host);
    if(FAILED(hr)&&is_host(host)) {
        StringCchPrintfW(message,ARRAYSIZE(message),
            L"WinBlood could not confirm a visible window for %ls (0x%08lX).\n\n"
            L"End this trial and retry the app on the Windows desktop? Your other apps will stay open.",id,hr);
        if(MessageBoxW(NULL,message,L"WinBlood Start",MB_YESNO|MB_DEFBUTTON2|MB_ICONWARNING)==IDYES&&is_host(host)) {
            // Ask the guardian for the normal handoff, without closing user apps.
            if(signal_switch(stop_name)) {
                for(int i=0;i<300;i++) {
                    HWND tray=FindWindowW(L"Shell_TrayWnd",NULL);
                    HWND desktop=GetShellWindow();
                    DWORD shell_pid=0,tray_pid=0;
                    if(desktop&&tray&&IsWindowVisible(tray)&&
                       GetWindowThreadProcessId(desktop,&shell_pid)&&GetWindowThreadProcessId(tray,&tray_pid)&&
                       shell_pid==tray_pid&&SendMessageTimeoutW(tray,WM_NULL,0,0,SMTO_ABORTIFHUNG,250,NULL)) {
                        hr=retry_on_desktop(id);
                        break;
                    }
                    Sleep(100);
                }
            }
            if(FAILED(hr)) {
                StringCchPrintfW(message,ARRAYSIZE(message),
                    L"Could not retry %ls (0x%08lX).\nIf the desktop is missing, use Ctrl+Shift+Esc and run explorer.exe.",id,hr);
                MessageBoxW(NULL,message,L"WinBlood Start",MB_OK|MB_ICONWARNING);
            }
        }
    }
    CoUninitialize();
    return FAILED(hr)?1:0;
}
