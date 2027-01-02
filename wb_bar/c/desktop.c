#define _CRT_SECURE_NO_WARNINGS
#define COBJMACROS
#include "../../wb_native/c/theme.h"
#include "../../wb_native/c/update.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <strsafe.h>
#include "switcher.h"
#include "display.h"

int wb_audio(int capture,int step,BOOL *muted);
int wb_devices(HWND,POINT,int,int);
void wb_mixer(HWND owner,POINT pt);
int wb_attach(DWORD parent,int mode);
int wb_ready(DWORD parent);
HANDLE wb_guard_handle(void);
void wb_detach(void);
int32_t wb_bar_execute(uint32_t id);
int32_t wb_bar_place(uint64_t index,uint64_t x,uint64_t y,uint64_t r,uint64_t b);
uint64_t wb_bar_task_count(void);

enum { MAX_DISPLAYS=16, MAX_TASKS=256, MAX_ENTRIES=4096, MAX_ICONS=32,
       CMD_TILE=1,CMD_THEME=2,CMD_PIN=3,CMD_GROUP=4,CMD_CLIP_MENU=9,CMD_CLIP_READ=10,CMD_CATALOG=11,CMD_ENTRY=100 };
typedef struct {
    HMONITOR monitor;
    WCHAR device[CCHDEVICENAME];
    HWND desk,rail;
    RECT bounds;
    int dpi,h;
    HFONT regular,strong,symbol;
    RECT pinned[64];
    RECT tasks[MAX_TASKS],clock,start,search,quick,show,tray,notify[MAX_ICONS];
    int overflow;
    HWND fullscreen;
    ULONGLONG hold_until;
} Display;
typedef struct {
    WCHAR name[128],path[1024],args[128];
    UINT glyph;
} Entry;
typedef struct { HWND h; DWORD pid; HMONITOR monitor; WCHAR title[180],exe[MAX_PATH]; WCHAR appid[132]; int key,group_size,member; uint64_t order; } Task;
typedef struct {
    HWND owner;
    DWORD pid,id,message,version,state;
    UINT serial;
    HICON image;
    GUID guid;
    WCHAR tip[128];
} Icon;
typedef struct { WCHAR file[1024],label[260]; int image,display,col,row; RECT rect; } Shortcut;

static Display displays[MAX_DISPLAYS],*current;
static int ndisplays,primary,ntasks,nentries,builtin,nicons,nshortcuts;
static Task tasks[MAX_TASKS],snapshot[MAX_TASKS];
static Icon icons[MAX_ICONS];
static Shortcut shortcuts[512];
static Entry *entries;
static HWND control,start,edit,calendar;
static HINSTANCE module;
static HWINEVENTHOOK hooks[6];
static UINT shell_msg;
static int stopping,rebuild_pending,refresh_pending,testing;
static uint32_t command;
static int filtered[MAX_ENTRIES],matches,selected,first,rows;
static WNDPROC old_edit;
static HIMAGELIST images;
static HANDLE directory_watch[4];
static WCHAR folders[2][MAX_PATH];
static Task minimized[MAX_TASKS];
static int minimized_count,group_pending;
uint64_t wb_bar_windows(void) {
    for(int i=0;i<ntasks;i++) tasks[i].group_size=0;
    return ntasks;
}
uint64_t wb_bar_window_key(uint64_t i) { return i<ntasks?tasks[i].key:0; }
uint8_t wb_bar_foreground(uint64_t i) { return i<ntasks&&tasks[i].h==GetForegroundWindow(); }
int32_t wb_bar_button(uint64_t i,uint64_t count) {
    if(i>=ntasks||count>MAX_TASKS) return -1;
    Task *anchor=&tasks[tasks[i].key];
    anchor->group_size=(int)count;
    anchor->member=(int)i;
    return 0;
}
static int px(Display *d,int size) { return MulDiv(size,d->dpi,96); }
static void fill(HDC dc,RECT r,COLORREF c) {
    SetDCBrushColor(dc,c); FillRect(dc,&r,GetStockObject(DC_BRUSH));
}
static void box(HDC dc,RECT r,COLORREF color,int radius) {
    SetDCBrushColor(dc,color);
    HGDIOBJ brush=SelectObject(dc,GetStockObject(DC_BRUSH)), pen=SelectObject(dc,GetStockObject(NULL_PEN));
    RoundRect(dc,r.left,r.top,r.right,r.bottom,radius,radius);
    SelectObject(dc,pen); SelectObject(dc,brush);
}
static void label(HDC dc,HFONT f,RECT r,COLORREF c,const WCHAR *text,int align) {
    HGDIOBJ old=SelectObject(dc,f);
    SetTextColor(dc,c);
    DrawTextW(dc,text,-1,&r,DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX|align);
    SelectObject(dc,old);
}
#include "desktop_util.h"
int32_t wb_bar_add(const char *s,size_t len,const char *path,size_t n,const char *args,size_t a,uint32_t glyph) {
    if(!entries) entries=calloc(MAX_ENTRIES,sizeof(*entries));
    if(!entries||nentries>=MAX_ENTRIES) return -1;
    Entry *e=&entries[nentries++];
    e->glyph=glyph;
    return convert(s,len,e->name,128)&&convert(path,n,e->path,1024)&&convert(args,a,e->args,128)?0:-1;
}
static int compare_entries(const void *a,const void *b) {
    return _wcsicmp(((const Entry*)a)->name,((const Entry*)b)->name);
}
static void scan_links(const WCHAR *dir,int depth) {
    WCHAR pattern[1024];
    if(depth>10||FAILED(StringCchPrintfW(pattern,1024,L"%ls\\*",dir))) return;
    WIN32_FIND_DATAW fd;
    HANDLE find=FindFirstFileW(pattern,&fd);
    if(find==INVALID_HANDLE_VALUE) return;
    do {
        if(fd.cFileName[0]=='.'||fd.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_SYSTEM)) continue;
        WCHAR path[1024];
        if(FAILED(StringCchPrintfW(path,1024,L"%ls\\%ls",dir,fd.cFileName))) continue;
        if(fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) { scan_links(path,depth+1); continue; }
        WCHAR *ext=wcsrchr(fd.cFileName,'.');
        if(!ext||_wcsicmp(ext,L".lnk")) continue;
        if(nentries>=MAX_ENTRIES) break;
        *ext=0;
        Entry *e=&entries[nentries++];
        StringCchCopyW(e->name,128,fd.cFileName);
        wcscpy(e->path,path); e->glyph=0xe71d;
    } while(FindNextFileW(find,&fd));
    FindClose(find);
}
#include "desktop_apps.h"
#define APPS_READY (WM_APP+141)
static AppCatalog *packages;
static PVOID volatile incoming;
static LONG volatile scan_running;
static int primary_catalog;
static DWORD WINAPI scan_apps(void *sender) {
    AppCatalog *apps=calloc(1,sizeof(*apps));
    if(apps) {
        HRESULT hr=CoInitializeEx(NULL,COINIT_APARTMENTTHREADED);
        if(SUCCEEDED(hr)) {
            hr=enumerate_applications(apps);
            CoUninitialize();
        }
        if(FAILED(hr)) { free(apps); apps=NULL; }
    }
    // Never dereference pointers from messages sent by other processes.
    InterlockedExchangePointer(&incoming,apps);
    InterlockedExchange(&scan_running,2);
    PostMessageW((HWND)sender,APPS_READY,0,0);
    return 0;
}
static void request_apps(void) {
    if(!primary_catalog||scan_running) return;
    InterlockedExchange(&scan_running,1);
    HANDLE thread=CreateThread(NULL,0,scan_apps,control,0,NULL);
    if(thread) CloseHandle(thread);
    else InterlockedExchange(&scan_running,0);
}
static const WCHAR *system_package(const WCHAR *target) {
    if(!wcscmp(target,L"system:calc.exe")) return L"Microsoft.WindowsCalculator_8wekyb3d8bbwe!App";
    if(!wcscmp(target,L"system:notepad.exe")) return L"Microsoft.WindowsNotepad_8wekyb3d8bbwe!App";
    return NULL;
}
static const WCHAR *installed_target(const WCHAR *target) {
    const WCHAR *id=system_package(target);
    if(id&&packages) for(UINT i=0;i<packages->count;i++)
        if(!_wcsicmp(packages->items[i].id,id)) return id;
    return NULL;
}
static void add_registered_apps(void) {
    if(!packages) return;
    const WCHAR *calc=system_package(L"system:calc.exe"),*notes=system_package(L"system:notepad.exe");
    for(UINT k=0;k<packages->count&&nentries<MAX_ENTRIES;k++){
        RegisteredApplication *app=&packages->items[k];
        if(!_wcsicmp(app->id,calc)||!_wcsicmp(app->id,notes)) continue;
        Entry *e=&entries[nentries];
        if(FAILED(StringCchPrintfW(e->path,ARRAYSIZE(e->path),L"shell:AppsFolder\\%ls",app->id))) continue;
        StringCchCopyW(e->name,ARRAYSIZE(e->name),app->name);
        e->args[0]=0; e->glyph=0xe71d;
        nentries++;
    }
}

static void catalog(void) {
    nentries=builtin;
    for(int i=0;i<2;i++) {
        WCHAR dir[MAX_PATH];
        if(SUCCEEDED(SHGetFolderPathW(NULL,i?CSIDL_COMMON_PROGRAMS:CSIDL_PROGRAMS,NULL,0,dir))) scan_links(dir,0);
    }
    add_registered_apps();
    qsort(entries+builtin,nentries-builtin,sizeof(Entry),compare_entries);
}
static void layout_items(void);
static void refresh_desktop(void) {
    nshortcuts=0;
    for(int i=0;i<2;i++) {
        if(!folders[i][0]) continue;
        WCHAR pattern[MAX_PATH+4];
        swprintf(pattern,ARRAYSIZE(pattern),L"%ls\\*",folders[i]);
        WIN32_FIND_DATAW fd;
        HANDLE h=FindFirstFileW(pattern,&fd);
        if(h==INVALID_HANDLE_VALUE) continue;
        do {
            if(fd.cFileName[0]=='.'||fd.dwFileAttributes&(FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_SYSTEM)) continue;
            if(nshortcuts==ARRAYSIZE(shortcuts)) break;
            Shortcut *s=&shortcuts[nshortcuts++];
            swprintf(s->file,1024,L"%ls\\%ls",folders[i],fd.cFileName);
            wcscpy(s->label,fd.cFileName);
            WCHAR *ext=wcsrchr(s->label,'.');
            if(ext&&!_wcsicmp(ext,L".lnk")) *ext=0;
            SHFILEINFOW info={0};
            DWORD_PTR list=SHGetFileInfoW(s->file,fd.dwFileAttributes,&info,sizeof(info),
                SHGFI_SYSICONINDEX|SHGFI_LARGEICON|SHGFI_USEFILEATTRIBUTES);
            if(list) images=(HIMAGELIST)list;
            s->image=info.iIcon;
            SetRectEmpty(&s->rect);
        } while(FindNextFileW(h,&fd));
        FindClose(h);
    }
    if(ndisplays) layout_items();
}

static int spawn(const WCHAR *exe,const WCHAR *args) {
    WCHAR cmd[2304],desktop[80],dir[MAX_PATH];
    DWORD size;
    if(!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,desktop,sizeof(desktop),&size)) return 0;
    if(FAILED(StringCchPrintfW(cmd,ARRAYSIZE(cmd),L"\"%ls\" %ls",exe,args))) return 0;
    STARTUPINFOW si={.cb=sizeof(si),.lpDesktop=desktop};
    PROCESS_INFORMATION pi={0};
    if(FAILED(SHGetFolderPathW(NULL,CSIDL_PROFILE,NULL,0,dir))) return 0;
    if(!CreateProcessW(exe,cmd,NULL,NULL,FALSE,0,NULL,dir,&si,&pi)) return 0;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return 1;
}
#include "desktop_start.h"
#include "desktop_launch.h"
#include "desktop_package.h"
static HRESULT launch_error;
static int launch(Entry *e) {
    launch_error=S_OK;
    if(e>=entries+builtin) {
        launch_error=open_shortcut(e->path,e->name);
        return SUCCEEDED(launch_error);
    }
    const WCHAR *id=installed_target(e->path);
    if(id) { launch_error=open_package(id); return SUCCEEDED(launch_error); }
    WCHAR path[MAX_PATH],system[MAX_PATH];
    if(e<entries+builtin&&!wcscmp(e->path,L"shell:recent")) { recent_documents(current); return 1; }
    if(e<entries+builtin&&!wcsncmp(e->path,L"session:",8)) {
        if(!confirm_session(e)) return 1;
        if(!wcscmp(e->path,L"session:lock")) return LockWorkStation();
        DWORD n=GetSystemDirectoryW(system,MAX_PATH);
        if(!n||n>=MAX_PATH||FAILED(StringCchPrintfW(path,MAX_PATH,L"%ls\\shutdown.exe",system))) return 0;
        return spawn(path,e->args);
    }
    if(!wcsncmp(e->path,L"ms-settings:",12)) {
        int ok=(INT_PTR)ShellExecuteW(NULL,L"open",e->path,NULL,NULL,SW_SHOWNORMAL)>32;
        if(ok&&!wcsncmp(e->path,L"ms-settings:",12)) wb_settings_notice();
        return ok;
    }
    if(!wcsncmp(e->path,L"system:",7)||!wcsncmp(e->path,L"windows:",8)) {
        int win=e->path[0]=='w';
        DWORD n=win?GetWindowsDirectoryW(system,MAX_PATH):GetSystemDirectoryW(system,MAX_PATH);
        if(!n||n>=MAX_PATH||FAILED(StringCchPrintfW(path,MAX_PATH,L"%ls\\%ls",system,e->path+(win?8:7)))) return 0;
    } else if(!wb_neighbor(path,e->path)) return 0;
    if(e<entries+builtin&&!wcscmp(e->path,L"zrq-gov-tray.exe")) {
        DWORD bytes;
        WCHAR desktop[64],args[160];
        if(!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,desktop,sizeof(desktop),&bytes)) return 0;
        if(FAILED(StringCchPrintfW(args,ARRAYSIZE(args),L"%ls_%ls",e->args,desktop))) return 0;
        return spawn(path,args);
    }
    if(!_wcsicmp(e->path,L"system:Taskmgr.exe"))
        return (INT_PTR)ShellExecuteW(NULL,L"open",path,NULL,NULL,SW_SHOWNORMAL)>32;
    return spawn(path,e->args);
}
static int valid(Task *t) {
    DWORD pid=0;
    return GetWindowThreadProcessId(t->h,&pid)&&pid==t->pid;
}
static struct { HWND h;DWORD pid;uint64_t order; } prior[MAX_TASKS];
static int previous;
static uint64_t next_order;
static int task_order(const void *x,const void *y) {
    const Task *a=x,*b=y;
    return (a->order>b->order)-(a->order<b->order);
}
static void task_identity(Task *t) {
    static const PROPERTYKEY appid={{0x9f4c2855,0x9f79,0x4b39,{0xa8,0xd0,0xe1,0xd4,0x2d,0xe1,0xd5,0xf3}},5};
    static const GUID iid={0x886d8eeb,0x8cf2,0x4446,{0x8d,0x02,0xcd,0xba,0x1d,0xbd,0xcf,0x99}};
    IPropertyStore *store=NULL;
    t->appid[0]=0;
    if(SUCCEEDED(SHGetPropertyStoreForWindow(t->h,&iid,(void**)&store))) {
        PROPVARIANT v={0};
        if(SUCCEEDED(IPropertyStore_GetValue(store,&appid,&v))&&v.vt==VT_LPWSTR&&v.pwszVal)
            StringCchCopyW(t->appid,132,v.pwszVal);
        PropVariantClear(&v);
        IPropertyStore_Release(store);
    }
}
static BOOL CALLBACK collect(HWND h,LPARAM arg) {
    if(ntasks==MAX_TASKS||!IsWindowVisible(h)) return TRUE;
    LONG_PTR ex=GetWindowLongPtrW(h,GWL_EXSTYLE);
    if(!(ex&WS_EX_APPWINDOW)&&((ex&(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE))||GetWindow(h,GW_OWNER))) return TRUE;
    DWORD cloaked=0,pid=0;
    DwmGetWindowAttribute(h,DWMWA_CLOAKED,&cloaked,sizeof(cloaked));
    GetWindowThreadProcessId(h,&pid);
    if(cloaked||(!testing&&pid==GetCurrentProcessId())) return TRUE;
    Task *t=&tasks[ntasks];
    WCHAR cls[128]={0};
    GetClassNameW(h,cls,128);
    if(!GetWindowTextW(h,t->title,180)) {
        if(!(ex&WS_EX_APPWINDOW)&&wcscmp(cls,L"ApplicationFrameWindow")) return TRUE;
        StringCchCopyW(t->title,180,cls);
    }
    t->h=h; t->pid=pid;
    t->monitor=MonitorFromWindow(h,MONITOR_DEFAULTTONEAREST);
    t->key=ntasks; t->group_size=1; t->exe[0]=0;
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(process) {
        DWORD size=MAX_PATH;
        if(!QueryFullProcessImageNameW(process,0,t->exe,&size)) t->exe[0]=0;
        CloseHandle(process);
    }
    task_identity(t);
    t->order=++next_order;
    for(int i=0;i<previous;i++) if(prior[i].h==h&&prior[i].pid==pid) { t->order=prior[i].order;break; }
    ntasks++;
    return TRUE;
}
static void redraw(void) {
    for(int i=0;i<ndisplays;i++) InvalidateRect(displays[i].rail,NULL,FALSE);
}
static void cancel_banners(UINT serial);
static void remove_icon(int i) {
    cancel_banners(icons[i].serial);
    if(icons[i].image) DestroyIcon(icons[i].image);
    icons[i]=icons[--nicons];
}
// Convert a visible target into the outer HWND rectangle. DWM reports physical
// pixels. Ignore stale composition bounds during a monitor or state transition.
static RECT frame_padding(HWND h,Display *d,RECT r) {
    RECT f,p={0};
    if(SUCCEEDED(DwmGetWindowAttribute(h,DWMWA_EXTENDED_FRAME_BOUNDS,&f,sizeof(f)))) {
        int limit=px(d,16);
        HMONITOR source=MonitorFromWindow(h,MONITOR_DEFAULTTONEAREST);
        int scale=d->dpi;
        for(int i=0;i<ndisplays;i++) if(displays[i].monitor==source) scale=displays[i].dpi;
        int v[]={f.left-r.left,f.top-r.top,r.right-f.right,r.bottom-f.bottom};
        LONG *out[]={&p.left,&p.top,&p.right,&p.bottom};
        for(int i=0;i<4;i++) {
            int n=MulDiv(v[i],d->dpi,scale);
            if(n>=0&&n<=limit) *out[i]=n;
        }
    }
    return p;
}
static RECT work_rect(Display *d) {
    RECT a=d->bounds;
    a.bottom-=d->h;
    return a;
}
static int place_visible(HWND h,Display *d,RECT target) {
    RECT r;
    if(!GetWindowRect(h,&r)) return 0;
    RECT p=frame_padding(h,d,r);
    target.left-=p.left; target.top-=p.top;
    target.right+=p.right; target.bottom+=p.bottom;
    return EqualRect(&r,&target)||SetWindowPos(h,NULL,target.left,target.top,
        target.right-target.left,target.bottom-target.top,SWP_NOZORDER|SWP_NOACTIVATE|SWP_ASYNCWINDOWPOS);
}
// Keep work-area changes local to this desktop. SPI_SETWORKAREA would
// also resize Explorer's windows on the user's original desktop.
static void fit_apps(HWND foreground) {
    int any_fullscreen=0;
    for(int i=0;i<ndisplays;i++) {
        Display *d=&displays[i];
        int fullscreen=0;
        for(int j=0;j<ntasks;j++) {
            Task *task=&tasks[j];
            if(task->monitor!=d->monitor||!valid(task)||IsIconic(task->h)) continue;
            RECT r,a=d->bounds;
            if(!GetWindowRect(task->h,&r)) continue;
            LONG_PTR style=GetWindowLongPtrW(task->h,GWL_STYLE);
            if((task->h==foreground||task->h==d->fullscreen)&&!(style&WS_CAPTION)&&r.left<=a.left&&r.top<=a.top&&
                r.right>=a.right&&r.bottom>=a.bottom) {
                LONG_PTR ex=GetWindowLongPtrW(task->h,GWL_EXSTYLE);
                if(ex&(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|WS_EX_TRANSPARENT)) continue;
                if(task->h==foreground) {
                    d->fullscreen=task->h;d->hold_until=GetTickCount64()+450;fullscreen=1;
                } else if(GetAncestor(foreground,GA_ROOTOWNER)==task->h||
                    (GetWindowLongPtrW(foreground,GWL_EXSTYLE)&(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE))) fullscreen=1;
                else if(GetTickCount64()<d->hold_until) { fullscreen=1;SetTimer(control,4,480,NULL); }
                continue;
            }
            if(!IsZoomed(task->h)||!(style&(WS_CAPTION|WS_THICKFRAME))) continue;
            RECT pad=frame_padding(task->h,d,r);
            int edge=work_rect(d).bottom+pad.bottom;
            if(r.bottom!=edge&&edge>r.top)
                SetWindowPos(task->h,NULL,r.left,r.top,r.right-r.left,edge-r.top,
                    SWP_NOZORDER|SWP_NOACTIVATE|SWP_ASYNCWINDOWPOS);
        }
        if(!fullscreen) d->fullscreen=NULL;
        if(fullscreen) any_fullscreen=1;
        if(IsWindowVisible(d->rail)==fullscreen)
            ShowWindow(d->rail,fullscreen?SW_HIDE:SW_SHOWNOACTIVATE);
    }
    if(any_fullscreen) cancel_banners(0);
}
static void refresh(void) {
    previous=ntasks;
    for(int i=0;i<previous;i++) {
        prior[i].h=tasks[i].h;prior[i].pid=tasks[i].pid;prior[i].order=tasks[i].order;
    }
    ntasks=0;
    EnumDesktopWindows(GetThreadDesktop(GetCurrentThreadId()),collect,0);
    qsort(tasks,ntasks,sizeof(Task),task_order);
    for(int i=0;i<ntasks;i++) {
        Task *t=&tasks[i];
        t->key=t->member=i;
        WCHAR *leaf=wcsrchr(t->exe,'\\');
        int hosted=leaf&&(!_wcsicmp(leaf+1,L"ApplicationFrameHost.exe")||!_wcsicmp(leaf+1,L"python.exe")||
            !_wcsicmp(leaf+1,L"javaw.exe")||!_wcsicmp(leaf+1,L"rundll32.exe"));
        for(int j=0;j<i;j++) {
            Task *other=&tasks[j];
            if(other->monitor!=t->monitor) continue;
            int same=t->appid[0]||other->appid[0]?!wcscmp(t->appid,other->appid):
                !hosted&&(other->pid==t->pid||(t->exe[0]&&!_wcsicmp(t->exe,other->exe)));
            if(same) { t->key=other->key;break; }
        }
    }
    fit_apps(GetForegroundWindow());
    group_pending=1;
    for(int i=nicons-1;i>=0;i--) if(!IsWindow(icons[i].owner)) remove_icon(i);
    redraw();
}
static void queue_tasks(void) {
    if(control&&!refresh_pending) { refresh_pending=1; SetTimer(control,2,65,NULL); }
}
static void CALLBACK changed(HWINEVENTHOOK hook,DWORD event,HWND h,LONG object,LONG child,DWORD tid,DWORD time) {
    if(event==EVENT_OBJECT_LOCATIONCHANGE&&(object!=OBJID_WINDOW||child||!IsZoomed(h))) return;
    if(h&&object==OBJID_WINDOW&&!child&&(event==EVENT_OBJECT_DESTROY||GetAncestor(h,GA_ROOT)==h)) queue_tasks();
}
static void focus_task(Task *t) {
    if(!valid(t)) return;
    if(IsIconic(t->h)) ShowWindowAsync(t->h,SW_RESTORE);
    SetForegroundWindow(t->h);
}
static void show_desktop(Display *d) {
    int restored=0;
    for(int i=minimized_count-1;i>=0;i--) {
        Task *t=&minimized[i];
        if(!valid(t)||!IsIconic(t->h)) { *t=minimized[--minimized_count]; continue; }
        if(t->monitor!=d->monitor) continue;
        ShowWindowAsync(t->h,SW_RESTORE);
        *t=minimized[--minimized_count]; restored=1;
    }
    if(restored) return;
    for(int i=0;i<ntasks&&minimized_count<MAX_TASKS;i++)
        if(tasks[i].monitor==d->monitor&&!IsIconic(tasks[i].h)&&valid(&tasks[i])) {
            minimized[minimized_count++]=tasks[i];
            ShowWindowAsync(tasks[i].h,SW_MINIMIZE);
        }
}
static void switch_window(Display *d) {
    if(!ntasks) return;
    Task *options=malloc(ntasks*sizeof(Task));
    if(!options) return;
    int count=ntasks;
    memcpy(options,tasks,count*sizeof(Task));
    HMENU menu=CreatePopupMenu();
    for(int i=0;i<count;i++) {
        WCHAR name[220];
        int display=0;
        for(int j=0;j<ndisplays;j++) if(displays[j].monitor==options[i].monitor) display=j+1;
        swprintf(name,220,L"%d  ·  %ls%ls",display,IsIconic(options[i].h)?L"[min] ":L"",options[i].title);
        AppendMenuW(menu,MF_STRING|(options[i].h==GetForegroundWindow()?MF_CHECKED:0),i+1,name);
    }
    SetForegroundWindow(d->rail);
    int pick=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON|TPM_BOTTOMALIGN,
        d->bounds.left+px(d,10),d->bounds.bottom-d->h,0,d->rail,NULL);
    DestroyMenu(menu);
    if(pick>0&&pick<=count) focus_task(&options[pick-1]);
    free(options);
}
uint64_t wb_bar_task_count(void) {
    int count=0;
    for(int i=0;i<ntasks;i++) if(tasks[i].monitor==current->monitor&&!IsIconic(tasks[i].h)) snapshot[count++]=tasks[i];
    return count;
}
int32_t wb_bar_place(uint64_t index,uint64_t x,uint64_t y,uint64_t r,uint64_t b) {
    if(index>=MAX_TASKS||!valid(&snapshot[index])) return -1;
    HWND h=snapshot[index].h;
    RECT a=work_rect(current);
    int w=a.right-a.left,height=a.bottom-a.top;
    if(IsZoomed(h)||IsIconic(h)) ShowWindowAsync(h,SW_RESTORE);
    RECT target={a.left+MulDiv((int)x,w,10000),a.top+MulDiv((int)y,height,10000),
        a.left+MulDiv((int)r,w,10000),a.top+MulDiv((int)b,height,10000)};
    return place_visible(h,current,target)?0:-1;
}
static void task_menu(Display *d,int i,POINT p) {
    Task t=tasks[i];
    HMENU menu=CreatePopupMenu();
    const WCHAR *names[]={L"Activate",L"Minimize",L"Maximize",L"Left half",L"Right half",L"Next display",L"Tile this display",L"Close window"};
    for(int j=0;j<8;j++) AppendMenuW(menu,MF_STRING|(j==5&&ndisplays<2?MF_GRAYED:0),j+1,names[j]);
    int a=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,d->rail,NULL);
    DestroyMenu(menu);
    if(!valid(&t)||!a) return;
    current=d;
    snapshot[0]=t;
    if(a==1) focus_task(&t);
    if(a==2||a==3) ShowWindowAsync(t.h,a==2?SW_MINIMIZE:SW_MAXIMIZE);
    if(a==4||a==5) wb_bar_place(0,a==4?0:5000,0,a==4?5000:10000,10000);
    if(a==6) { current=&displays[(d-displays+1)%ndisplays]; wb_bar_place(0,0,0,10000,10000); queue_tasks(); }
    if(a==7) command=CMD_TILE;
    if(a==8) PostMessageW(t.h,WM_CLOSE,0,0);
}

static int pins[64],npins,pin_choice;
static int pinned(int index) {
    for(int i=0;i<npins;i++) if(pins[i]==index) return 1;
    return 0;
}
static void entry_key(int index,WCHAR *key) {
    Entry *e=&entries[index];
    if(index<builtin) swprintf(key,1152,L"%ls|%ls",e->path,e->args);
    else wcscpy(key,e->path);
}
int32_t wb_bar_pin(const char *s,size_t n) {
    if(!n) { npins=0; redraw(); return 0; }
    WCHAR value[1152],key[1152];
    if(npins==64||!convert(s,n,value,1152)) return -1;
    for(int i=0;i<nentries;i++) {
        entry_key(i,key);
        if(!wcscmp(value,key)&&!pinned(i)) { pins[npins++]=i; return 0; }
    }
    return 1;
}
uint64_t wb_bar_selected_path(char *buf,size_t size) {
    if(pin_choice<0||pin_choice>=nentries) return 0;
    WCHAR key[1152];
    entry_key(pin_choice,key);
    return WideCharToMultiByte(CP_UTF8,0,key,(int)wcslen(key),buf,(int)size,NULL,NULL);
}
static void filter_start(void) {
    WCHAR query[160]={0};
    GetWindowTextW(edit,query,160);
    matches=first=selected=0;
    for(int k=0;k<nentries+npins;k++) {
        int i=k<npins?pins[k]:k-npins;
        if(k>=npins&&pinned(i)) continue;
        const WCHAR *p=query;
        int ok=1;
        while(*p) {
            while(*p==' ') p++;
            const WCHAR *word=p;
            while(*p&&*p!=' ') p++;
            if(p>word&&FindNLSStringEx(LOCALE_NAME_USER_DEFAULT,FIND_FROMSTART|NORM_IGNORECASE,
               entries[i].name,-1,word,(int)(p-word),NULL,NULL,NULL,0)<0) { ok=0; break; }
        }
        if(ok) filtered[matches++]=i;
    }
    InvalidateRect(start,NULL,FALSE);
}
static void choose(int i) {
    if(i<0||i>=matches) return;
    command=CMD_ENTRY+filtered[i];
    ShowWindow(start,SW_HIDE);
}
static void move_selection(int delta) {
    if(!matches) return;
    selected+=delta;
    if(selected<0) selected=0;
    if(selected>=matches) selected=matches-1;
    if(selected<first) first=selected;
    if(selected>=first+rows) first=selected-rows+1;
    InvalidateRect(start,NULL,FALSE);
}
static LRESULT CALLBACK search_proc(HWND h,UINT m,WPARAM w,LPARAM l) {
    if(m==WM_KEYDOWN) {
        if(w==VK_ESCAPE) { ShowWindow(start,SW_HIDE); return 0; }
        if(w==VK_RETURN) { choose(selected); return 0; }
        if(w=='R'&&GetKeyState(VK_CONTROL)<0) {
            for(int i=0;i<builtin;i++) if(!wcscmp(entries[i].path,L"shell:recent")) {
                ShowWindow(start,SW_HIDE); command=CMD_ENTRY+i; break;
            }
            return 0;
        }
        if(w==VK_HOME&&GetKeyState(VK_CONTROL)<0) { move_selection(-matches); return 0; }
        if(w==VK_END&&GetKeyState(VK_CONTROL)<0) { move_selection(matches); return 0; }
        if(w=='P'&&GetKeyState(VK_CONTROL)<0&&matches) {
            pin_choice=filtered[selected]; command=CMD_PIN; return 0;
        }
        if(w==VK_DOWN||w==VK_UP||w==VK_PRIOR||w==VK_NEXT) {
            move_selection(w==VK_DOWN?1:w==VK_UP?-1:w==VK_NEXT?rows:-rows); return 0;
        }
    }
    if(m==WM_CHAR&&(w==VK_ESCAPE||w==VK_RETURN)) return 0;
    return CallWindowProcW(old_edit,h,m,w,l);
}
static void toggle_start(Display *d) {
    if(IsWindowVisible(start)) { ShowWindow(start,SW_HIDE); return; }
    current=d;
    RECT a=d->bounds;
    rows=(a.bottom-a.top-d->h-px(d,170))/px(d,38);
    if(rows>11) rows=11;
    if(rows<1) rows=1;
    int height=px(d,150)+rows*px(d,38);
    int max_h=a.bottom-a.top-d->h-16;
    if(height>max_h&&max_h>px(d,160)) height=max_h;
    int width=px(d,432);
    if(width>a.right-a.left-16) width=a.right-a.left-16;
    int y=a.bottom-d->h-height-8;
    if(y<a.top+8) y=a.top+8;
    SetWindowPos(start,HWND_TOPMOST,a.left+8,y,width,height,SWP_SHOWWINDOW);
    MoveWindow(edit,px(d,24),px(d,52),width-px(d,48),px(d,24),TRUE);
    SendMessageW(edit,WM_SETFONT,(WPARAM)d->regular,TRUE);
    SetWindowTextW(edit,L"");
    filter_start();
    SetForegroundWindow(start);
    SetFocus(edit);
}
static void paint_start(HDC dc,RECT r) {
    Display *d=current;
    int w=r.right;
    fill(dc,r,wb.surface);
    SetDCBrushColor(dc,wb.border); FrameRect(dc,&r,GetStockObject(DC_BRUSH));
    label(dc,d->strong,(RECT){px(d,18),0,w,px(d,42)},wb.text,L"WinBlood",DT_LEFT);
    WCHAR count[36];
    swprintf(count,36,L"%d results",matches);
    label(dc,d->regular,(RECT){0,0,w-px(d,18),px(d,42)},wb.muted,count,DT_RIGHT);
    box(dc,(RECT){px(d,14),px(d,44),w-px(d,14),px(d,84)},wb.panel,px(d,10));
    for(int i=0;i<rows&&first+i<matches;i++) {
        Entry *e=&entries[filtered[first+i]];
        int y=px(d,94)+i*px(d,38);
        RECT row={px(d,12),y,w-px(d,12),y+px(d,37)};
        if(selected==first+i) box(dc,row,wb.selection,px(d,9));
        wb_symbol(dc,d->symbol,(RECT){row.left,y,px(d,54),row.bottom},(WCHAR)e->glyph,
            selected==first+i?wb.accent_text:wb.muted);
        if(pinned(filtered[first+i])) {
            wb_symbol(dc,d->symbol,(RECT){row.right-px(d,36),y,row.right,row.bottom},0xe718,wb.accent_text);
            row.right-=px(d,36);
        }
        row.left=px(d,56);
        label(dc,d->regular,row,wb.text,e->name,DT_LEFT);
    }
    if(!matches) label(dc,d->regular,r,wb.muted,L"No matching apps or settings",DT_CENTER);
    int y=r.bottom-px(d,48);
    fill(dc,(RECT){1,y,w-1,r.bottom-1},wb.panel);
    label(dc,d->strong,(RECT){px(d,20),y,w/2,r.bottom},wb.text,L"Tile windows",DT_LEFT);
    label(dc,d->strong,(RECT){w/2,y,w-px(d,20),r.bottom},wb.accent_text,L"Return to Windows",DT_RIGHT);
}
static void quick_menu(Display *d,POINT p);
#include "desktop_items.h"
static void paint_desktop(Display *d,HDC dc,RECT r) {
    fill(dc,r,wb.bg);
    int w=r.right,h=r.bottom-d->h;
    // Draw only on desktop invalidation. Arc spacing follows the monitor scale.
    HGDIOBJ old=SelectObject(dc,GetStockObject(DC_PEN));
    for(int i=0;i<42;i++) {
        int a=18+(i<21?i:42-i)*5;
        SetDCPenColor(dc,RGB((GetRValue(wb.bg)*(255-a)+GetRValue(wb.accent)*a)/255,
            (GetGValue(wb.bg)*(255-a)+GetGValue(wb.accent)*a)/255,
            (GetBValue(wb.bg)*(255-a)+GetBValue(wb.accent)*a)/255));
        POINT line[]={{w/5,h+10},{w*3/5,h*(40+i)/100},{w*3/4,h*(110-i)/100},{w+10,h*(12+i)/100}};
        PolyBezier(dc,line,4);
    }
    SelectObject(dc,old);
    label(dc,d->regular,(RECT){0,px(d,60),w-px(d,34),px(d,90)},wb.muted,L"Ctrl + Alt + Backspace    Return to Windows",DT_RIGHT);
    for(int i=0;i<nshortcuts;i++) {
        Shortcut *s=&shortcuts[i];
        if(s->display!=(int)(d-displays)) continue;
        int x=s->rect.left,y=s->rect.top;
        if(i==chosen) box(dc,s->rect,wb.selection,px(d,8));
        if(images) ImageList_DrawEx(images,s->image,dc,x+px(d,37),y+px(d,6),px(d,32),px(d,32),CLR_NONE,CLR_NONE,ILD_TRANSPARENT|ILD_SCALE);
        RECT title=s->rect; title.top+=px(d,44);
        HGDIOBJ font=SelectObject(dc,d->regular);
        SetTextColor(dc,wb.text);
        DrawTextW(dc,s->label,-1,&title,DT_CENTER|DT_WORDBREAK|DT_END_ELLIPSIS|DT_NOPREFIX);
        SelectObject(dc,font);
    }
}

static void paint_rail(Display *d,HDC dc,RECT r) {
    int w=r.right,h=r.bottom;
    wb_fill_vertical(dc,&r,0,wb.surface_top,wb.surface_bottom);
    fill(dc,(RECT){0,0,w,1},wb.border);
    int unit=px(d,42);
    d->start=(RECT){px(d,8),px(d,6),px(d,80),h-px(d,6)};
    RECT start_box=d->start;
    wb_gloss_box(dc,&start_box,wb.radius?wb.radius:0,wb.accent_hi,wb.accent_lo,wb.accent);
    label(dc,d->strong,d->start,wb.on_accent,L"Start",DT_CENTER);
    d->search=(RECT){d->start.right,0,d->start.right+unit,h};
    wb_symbol(dc,d->symbol,d->search,0xe721,wb.text);
    d->show=(RECT){w-px(d,12),0,w,h};
    fill(dc,(RECT){d->show.left,px(d,9),d->show.left+1,h-px(d,9)},wb.border);
    d->clock=(RECT){d->show.left-px(d,82),0,d->show.left,h};
    SYSTEMTIME st; GetLocalTime(&st);
    WCHAR time[36];
    swprintf(time,36,L"%02d:%02d",st.wHour,st.wMinute);
    label(dc,d->strong,d->clock,wb.text,time,DT_CENTER);
    d->quick=(RECT){d->clock.left-unit,0,d->clock.left,h};
    wb_symbol(dc,d->symbol,d->quick,0xe713,wb.muted);
    int end=d->quick.left;
    SetRectEmpty(&d->tray);
    if(nicons) {
        d->tray=(RECT){end-unit,0,end,h};
        wb_symbol(dc,d->symbol,d->tray,0xe70e,wb.muted);
        end-=unit;
    }
    ZeroMemory(d->notify,sizeof(d->notify));
    for(int i=0;i<nicons&&end>px(d,295)&&end>w*2/3;i++) {
        if(icons[i].state&NIS_HIDDEN) continue;
        RECT a=d->notify[i]=(RECT){end-unit,0,end,h};
        HICON icon=icons[i].image;
        int size=px(d,18);
        if(icon) DrawIconEx(dc,a.left+(unit-size)/2,(h-size)/2,(HICON)icon,size,size,0,NULL,DI_NORMAL);
        else wb_symbol(dc,d->symbol,a,0xe9d9,wb.accent_text);
        end-=unit;
    }
    int count=0;
    for(int i=0;i<ntasks;i++) if(tasks[i].monitor==d->monitor&&tasks[i].group_size) count++;
    ZeroMemory(d->tasks,sizeof(d->tasks));
    d->overflow=0;
    ZeroMemory(d->pinned,sizeof(d->pinned));
    int x=d->search.right;
    // Preserve room for the running applications and overflow on narrower displays.
    int limit=x+(end-x)/3;
    for(int i=0;i<npins;i++) {
        Entry *entry=&entries[pins[i]];
        int width=pins[i]<builtin?unit:px(d,110);
        if(x+width>limit) break;
        RECT a=d->pinned[i]=(RECT){x,px(d,5),x+width-px(d,4),h-px(d,5)};
        box(dc,a,wb.panel,px(d,9));
        if(pins[i]<builtin) wb_symbol(dc,d->symbol,a,entry->glyph,wb.accent_text);
        else {
            a.left+=px(d,7); a.right-=px(d,7);
            label(dc,d->regular,a,wb.text,entry->name,DT_CENTER);
        }
        x+=width;
    }
    if(x>d->search.right) {
        fill(dc,(RECT){x,px(d,10),x+1,h-px(d,10)},wb.border);
        x+=px(d,6);
    }
    int space=end-x;
    if(!count||space<=0) return;
    int shown=count;
    if(count*px(d,98)>space) {
        d->overflow=end-unit;
        space-=unit;
        shown=space/px(d,98);
        wb_symbol(dc,d->symbol,(RECT){d->overflow,0,end,h},0xe712,wb.text);
    }
    if(shown<=0) return;
    int width=space/shown;
    if(width>px(d,216)) width=px(d,216);
    for(int i=0;i<ntasks&&shown>0;i++) {
        Task *t=&tasks[i];
        if(t->monitor!=d->monitor||!t->group_size) continue;
        RECT a=d->tasks[i]=(RECT){x,px(d,5),x+width-px(d,4),h-px(d,5)};
        int group_size=t->group_size;
        t=&tasks[t->member];
        int on=t->h==GetForegroundWindow();
        box(dc,a,on?wb.selection:wb.panel,px(d,9));
        if(on) fill(dc,(RECT){x+px(d,12),h-3,a.right-px(d,12),h},wb.selection_rail);
        a.left+=px(d,10); a.right-=px(d,8);
        if(group_size>1) {
            WCHAR number[12];
            swprintf(number,12,L"%d",group_size);
            label(dc,d->strong,a,wb.accent_text,number,DT_RIGHT);
            a.right-=px(d,28);
        }
        HICON icon=(HICON)GetClassLongPtrW(t->h,GCLP_HICONSM);
        if(!icon) icon=(HICON)GetClassLongPtrW(t->h,GCLP_HICON);
        int size=px(d,17);
        if(icon&&a.right-a.left>px(d,62)&&DrawIconEx(dc,a.left,(h-size)/2,icon,size,size,0,NULL,DI_NORMAL))
            a.left+=size+px(d,7);
        label(dc,d->regular,a,IsIconic(t->h)?wb.muted:wb.text,t->title,DT_LEFT);
        x+=width; shown--;
    }
}
static LRESULT CALLBACK popup_proc(HWND h,UINT m,WPARAM w,LPARAM l) {
    switch(m) {
    case WM_ACTIVATE:
        if(LOWORD(w)==WA_INACTIVE) ShowWindow(h,SW_HIDE);
        return 0;
    case WM_COMMAND:
        if(HIWORD(w)==EN_CHANGE&&edit) filter_start();
        return 0;
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)w,wb.text); SetBkColor((HDC)w,wb.panel);
        SetDCBrushColor((HDC)w,wb.panel); return (LRESULT)GetStockObject(DC_BRUSH);
    case WM_MOUSEWHEEL: {
        static int carry;
        int steps=wb_wheel_steps(&carry,w);
        if(steps) move_selection(-steps);
        return 0;
    }
    case WM_RBUTTONUP: {
        int y=GET_Y_LPARAM(l)-px(current,94);
        int i=y/px(current,38);
        if(y>=0&&i<rows&&first+i<matches) {
            pin_choice=filtered[first+i];
            POINT pt; GetCursorPos(&pt);
            HMENU menu=CreatePopupMenu();
            AppendMenuW(menu,MF_STRING,1,pinned(pin_choice)?L"Unpin from Start and taskbar\tCtrl+P":L"Pin to Start and taskbar\tCtrl+P");
            if(TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,h,NULL)) command=CMD_PIN;
            DestroyMenu(menu);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        RECT r; GetClientRect(h,&r);
        int y=GET_Y_LPARAM(l);
        if(y>=r.bottom-px(current,48)) {
            ShowWindow(h,SW_HIDE);
            if(GET_X_LPARAM(l)<r.right/2) command=CMD_TILE;
            else PostMessageW(control,WM_HOTKEY,1,0);
        } else if(y>=px(current,94)) {
            int row=(y-px(current,94))/px(current,38);
            if(row<rows&&first+row<matches) choose(first+row);
        }
        return 0;
    }
    case WM_CLOSE: ShowWindow(h,SW_HIDE); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PRINT: case WM_PRINTCLIENT: {
        HDC dc=(HDC)w;
        RECT r; GetClientRect(h,&r); SetBkMode(dc,TRANSPARENT);
        if(current) paint_start(dc,r);
        return TRUE;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc=BeginPaint(h,&ps);
        RECT r; GetClientRect(h,&r); SetBkMode(dc,TRANSPARENT);
        if(current) paint_start(dc,r);
        EndPaint(h,&ps); return 0;
    }
    }
    return DefWindowProcW(h,m,w,l);
}

// Win32 marshals Shell_NotifyIconW as a fixed-width packet. This class is
// registered only after verifying the dedicated test/trial desktop name.
typedef struct {
    DWORD magic,action,size,owner,id,flags,message,icon;
    WCHAR tip[128];
    DWORD state,mask;
    WCHAR body[256];
    DWORD version;
    WCHAR title[64];
    DWORD info;
    GUID guid;
    DWORD balloon;
} TrayWire;
_Static_assert(sizeof(TrayWire)==964,"notification wire layout");
static WCHAR notices[8][328];
static int nnotices;
static void notify_click(int i,UINT event,POINT pt);
#include "desktop_notices.h"
static BOOL notification(HWND h,const COPYDATASTRUCT *copy) {
    if(!copy||copy->dwData!=1||copy->cbData<sizeof(TrayWire)||!copy->lpData) return FALSE;
    TrayWire data;
    memcpy(&data,copy->lpData,sizeof(data));
    DWORD pid=0;
    if(data.magic!=0x34753423||data.size!=sizeof(data)-8||data.owner!=HandleToULong(h)||
        (h?(!same_desktop(h,&pid)||(!testing&&pid==GetCurrentProcessId())):
            (!(data.flags&NIF_GUID)||data.action==NIM_ADD||IsEqualGUID(&data.guid,&GUID_NULL)))) return FALSE;
    if((data.flags&NIF_MESSAGE)&&(data.message<WM_USER||data.message>0xffff)) return FALSE;
    int i=0;
    for(;i<nicons;i++) {
        Icon *candidate=&icons[i];
        if(h&&candidate->pid!=pid) continue;
        if(!h&&(!same_desktop(candidate->owner,&pid)||pid!=candidate->pid)) continue;
        if((data.flags&NIF_GUID)?IsEqualGUID(&candidate->guid,&data.guid):
           (candidate->owner==h&&candidate->id==data.id)) break;
    }
    if(data.action==NIM_DELETE) {
        if(i==nicons) return FALSE;
        remove_icon(i);
    } else if(data.action==NIM_SETVERSION) {
        if(i==nicons||data.version>NOTIFYICON_VERSION_4) return FALSE;
        icons[i].version=data.version;
    } else if(data.action==NIM_SETFOCUS) return i<nicons;
    else if(data.action==NIM_ADD||data.action==NIM_MODIFY) {
        if(i==MAX_ICONS||(data.action==NIM_MODIFY&&i==nicons)) return FALSE;
        if(i==nicons) {
            icons[nicons++]=(Icon){.owner=h,.id=data.id,.pid=pid,.serial=++next_serial,.guid=data.guid};
        }
        Icon *icon=&icons[i];
        if(data.flags&NIF_MESSAGE) icon->message=data.message;
        if(data.flags&NIF_STATE) icon->state=(icon->state&~data.mask)|(data.state&data.mask);
        if(data.flags&NIF_ICON) {
            HICON image=data.icon?CopyIcon((HICON)ULongToHandle(data.icon)):NULL;
            if(icon->image) DestroyIcon(icon->image);
            icon->image=image;
        }
        if(data.flags&NIF_TIP) {
            data.tip[127]=0;
            wcscpy(icon->tip,data.tip);
        }
        if((data.flags&NIF_INFO)&&data.body[0]) {
            data.title[63]=0; data.body[255]=0;
            memmove(notices+1,notices,sizeof(notices)-sizeof(notices[0]));
            swprintf(notices[0],328,L"%ls  %ls",data.title,data.body);
            if(nnotices<8) nnotices++;
            enqueue_banner(icon,&data);
        } else if(data.flags&NIF_INFO) cancel_banners(icon->serial);
    } else return FALSE;
    redraw();
    return TRUE;
}
// Only explicit clicks or keyboard selection may transfer foreground rights.
static int tray_user_action(UINT event) {
    return event==WM_LBUTTONDOWN||event==WM_LBUTTONUP||event==WM_RBUTTONDOWN||event==WM_RBUTTONUP||
           event==NIN_BALLOONUSERCLICK||event==NIN_SELECT||event==WM_CONTEXTMENU;
}
static void notify_click(int i,UINT event,POINT pt) {
    Icon *item=&icons[i];
    DWORD pid=0;
    if(!item->message||!GetWindowThreadProcessId(item->owner,&pid)||pid!=item->pid) return;
    if(tray_user_action(event)) AllowSetForegroundWindow(pid);
    UINT events[]={event,event==WM_RBUTTONUP?WM_CONTEXTMENU:event==WM_LBUTTONUP?NIN_SELECT:0};
    for(int j=0;j<2&&events[j];j++) {
        if(j&&item->version<NOTIFYICON_VERSION) break;
        if(item->version==NOTIFYICON_VERSION_4)
            PostMessageW(item->owner,item->message,MAKEWPARAM(pt.x,pt.y),MAKELPARAM(events[j],item->id));
        else PostMessageW(item->owner,item->message,item->id,events[j]);
    }
}
#include "desktop_clipboard.h"
static void quick_menu(Display *d,POINT p) {
    HMENU menu=CreatePopupMenu();
    SYSTEM_POWER_STATUS power={0};
    MEMORYSTATUSEX mem={.dwLength=sizeof(mem)};
    GlobalMemoryStatusEx(&mem);
    WCHAR status[128];
    swprintf(status,128,L"%lu%% memory in use",mem.dwMemoryLoad);
    AppendMenuW(menu,MF_STRING|MF_GRAYED,0,status);
    BOOL muted=FALSE;
    int volume=wb_audio(0,0,&muted);
    if(volume>=0) {
        swprintf(status,128,L"%ls   %d%%",muted?L"Unmute":L"Mute",volume);
        AppendMenuW(menu,MF_STRING,6,status);
        AppendMenuW(menu,MF_STRING,7,L"Volume down   −5%");
        AppendMenuW(menu,MF_STRING,8,L"Volume up   +5%");
    }
    AppendMenuW(menu,MF_STRING,18,L"Default output (all roles)");
    AppendMenuW(menu,MF_STRING,19,L"Default input (all roles)");
    AppendMenuW(menu,MF_STRING,14,L"App volumes");
    int mic=wb_audio(1,0,&muted);
    if(mic>=0) {
        HMENU input=CreatePopupMenu();
        swprintf(status,128,L"Microphone   %d%%%ls",mic,muted?L"   Muted":L"");
        AppendMenuW(input,MF_STRING,15,muted?L"Unmute microphone":L"Mute microphone");
        AppendMenuW(input,MF_STRING,16,L"Input down   −5%");
        AppendMenuW(input,MF_STRING,17,L"Input up   +5%");
        AppendMenuW(menu,MF_POPUP,(UINT_PTR)input,status);
    }
    if(GetSystemPowerStatus(&power)&&power.BatteryLifePercent<=100) {
        swprintf(status,128,L"%u%% battery",power.BatteryLifePercent);
        AppendMenuW(menu,MF_STRING|MF_GRAYED,0,status);
    }
    AppendMenuW(menu,MF_SEPARATOR,0,NULL);
    AppendMenuW(menu,MF_STRING,12,L"Tray applications\tCtrl+Alt+B");
    AppendMenuW(menu,MF_STRING|(quiet?MF_CHECKED:0),13,L"Quiet mode");
    if(nnotices) {
        HMENU sub=CreatePopupMenu();
        for(int i=0;i<nnotices;i++) AppendMenuW(sub,MF_STRING|MF_GRAYED,0,notices[i]);
        AppendMenuW(sub,MF_STRING,5,L"Clear notifications");
        AppendMenuW(menu,MF_POPUP,(UINT_PTR)sub,L"Notifications");
    }
    for(int i=4;i<=12&&i<builtin;i++) AppendMenuW(menu,MF_STRING,CMD_ENTRY+i,entries[i].name);
    AppendMenuW(menu,MF_SEPARATOR,0,NULL);
    AppendMenuW(menu,MF_STRING,11,L"Switch window\tCtrl+Alt+W");
    AppendMenuW(menu,MF_STRING,CMD_CLIP_MENU,L"Clipboard history\tCtrl+Alt+V");
    AppendMenuW(menu,MF_STRING,1,L"Tile windows\tCtrl+Alt+T");
    AppendMenuW(menu,MF_STRING,2,L"Reload theme and apps");
    AppendMenuW(menu,MF_STRING,3,L"Show desktop\tCtrl+Alt+D");
    AppendMenuW(menu,MF_STRING,4,L"Return to Windows\tCtrl+Alt+Backspace");
    int id=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,d->rail,NULL);
    DestroyMenu(menu);
    current=d;
    if(id==11) switch_window(d);
    else if(id==3) show_desktop(d);
    else if(id==4) PostMessageW(control,WM_HOTKEY,1,0);
    else if(id==5) { nnotices=0; SecureZeroMemory(notices,sizeof(notices)); cancel_banners(0); }
    else if(id==12) tray_menu(d,p,0);
    else if(id==13) { quiet=!quiet; if(quiet) cancel_banners(0); }
    else if(id==18||id==19) wb_devices(d->rail,p,id==19,0);
    else if(id==14) wb_mixer(d->rail,p);
    else if((id>=6&&id<=8)||(id>=15&&id<=17)) {
        int step=id>=15?id-15:id-6;
        if(wb_audio(id>=15,step==0?1:step==1?-5:5,&muted)<0) MessageBeep(MB_ICONWARNING);
    }
    else command=id;
}
static void calendar_popup(Display *d) {
    if(IsWindowVisible(calendar)) { ShowWindow(calendar,SW_HIDE); return; }
    RECT r={0};
    SendMessageW(calendar,MCM_GETMINREQRECT,0,(LPARAM)&r);
    int cw=r.right,ch=r.bottom;
    int max_w=d->bounds.right-d->bounds.left-16;
    int max_h=d->bounds.bottom-d->bounds.top-d->h-16;
    if(cw>max_w&&max_w>120) cw=max_w;
    if(ch>max_h&&max_h>120) ch=max_h;
    int cx=d->bounds.right-cw-8;
    int cy=d->bounds.bottom-d->h-ch-8;
    if(cx<d->bounds.left+8) cx=d->bounds.left+8;
    if(cy<d->bounds.top+8) cy=d->bounds.top+8;
    SetWindowPos(calendar,HWND_TOPMOST,cx,cy,cw,ch,SWP_SHOWWINDOW);
    SetForegroundWindow(calendar);
    SetFocus(calendar);
}
static LRESULT CALLBACK calendar_proc(HWND h,UINT m,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR ref) {
    if(m==WM_KILLFOCUS||m==WM_CLOSE||(m==WM_KEYDOWN&&w==VK_ESCAPE)) {
        ShowWindow(h,SW_HIDE);
        return 0;
    }
    return DefSubclassProc(h,m,w,l);
}
static void click_rail(Display *d,POINT pt,UINT event) {
    int right=event==WM_RBUTTONUP;
    POINT p=pt; ClientToScreen(d->rail,&p);
    if(PtInRect(&d->start,pt)&&event==WM_LBUTTONDOWN) { toggle_start(d); return; }
    for(int i=0;i<nicons;i++) if(PtInRect(&d->notify[i],pt)) {
        notify_click(i,event,p); return;
    }
    if(event!=WM_LBUTTONDOWN&&!right) return;
    if(PtInRect(&d->tray,pt)) { tray_menu(d,p,right); return; }
    for(int i=0;i<npins;i++) if(PtInRect(&d->pinned[i],pt)) {
        if(!right) command=CMD_ENTRY+pins[i];
        else {
            HMENU menu=CreatePopupMenu();
            AppendMenuW(menu,MF_STRING,1,L"Unpin from Start and taskbar");
            if(TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,d->rail,NULL)) {
                pin_choice=pins[i]; command=CMD_PIN;
            }
            DestroyMenu(menu);
        }
        return;
    }
    if(PtInRect(&d->show,pt)) { show_desktop(d); return; }
    if(PtInRect(&d->clock,pt)) { calendar_popup(d); return; }
    if(PtInRect(&d->search,pt)) { command=CMD_ENTRY+1; return; }
    if(PtInRect(&d->quick,pt)) { quick_menu(d,p); return; }
    if(d->overflow&&pt.x>=d->overflow) {
        HMENU menu=CreatePopupMenu();
        for(int i=0;i<ntasks;i++) if(tasks[i].monitor==d->monitor) AppendMenuW(menu,MF_STRING,i+1,tasks[i].title);
        int pick=TrackPopupMenu(menu,TPM_RETURNCMD,p.x,p.y,0,d->rail,NULL);
        DestroyMenu(menu);
        if(pick>0&&pick<=ntasks) focus_task(&tasks[pick-1]);
        return;
    }
    for(int i=0;i<ntasks;i++) if(PtInRect(&d->tasks[i],pt)) {
        if(tasks[i].group_size>1) {
            HMENU list=CreatePopupMenu();
            Task *copy=calloc(MAX_TASKS,sizeof(*copy));
            if(!copy) { DestroyMenu(list); return; }
            int n=0;
            for(int j=0;j<ntasks;j++) if(tasks[j].key==tasks[i].key) {
                copy[n++]=tasks[j];
                AppendMenuW(list,MF_STRING,n,tasks[j].title);
            }
            int picked=TrackPopupMenu(list,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,d->rail,NULL);
            DestroyMenu(list);
            if(!picked||picked>n) { free(copy); return; }
            Task *chosen=&copy[picked-1];
            if(!right) focus_task(chosen);
            else for(int j=0;j<ntasks;j++) if(tasks[j].h==chosen->h&&valid(chosen)) { task_menu(d,j,p); break; }
            free(copy);
        }
        else if(right) task_menu(d,i,p);
        else if(GetForegroundWindow()==tasks[i].h) ShowWindowAsync(tasks[i].h,SW_MINIMIZE);
        else focus_task(&tasks[i]);
        return;
    }
    if(right) quick_menu(d,p);
}
static void request_rebuild(void) {
    if(!rebuild_pending&&control) { rebuild_pending=1; SetTimer(control,3,250,NULL); }
}
static LRESULT CALLBACK surface_proc(HWND h,UINT m,WPARAM w,LPARAM l) {
    if(m==WM_NCCREATE) SetWindowLongPtrW(h,GWLP_USERDATA,(LONG_PTR)((CREATESTRUCTW*)l)->lpCreateParams);
    Display *d=(Display*)GetWindowLongPtrW(h,GWLP_USERDATA);
    if(!d) return DefWindowProcW(h,m,w,l);
    switch(m) {
    case WM_COPYDATA: return h==displays[primary].rail&&notification((HWND)w,(COPYDATASTRUCT*)l);
    case WM_WINDOWPOSCHANGING:
        if(h==d->desk) {
            WINDOWPOS *pos=(WINDOWPOS*)l;
            pos->hwndInsertAfter=HWND_BOTTOM; pos->flags&=~SWP_NOZORDER;
        }
        break;
    case WM_DPICHANGED: case WM_DISPLAYCHANGE: request_rebuild(); return 0;
    case WM_CLOSE: PostMessageW(control,WM_CLOSE,0,0); return 0;
    case WM_MOUSEACTIVATE: return h==d->rail?MA_NOACTIVATE:MA_ACTIVATE;
    case WM_CAPTURECHANGED: pressed=-1; return 0;
    case WM_MOUSEMOVE:
        if(h==d->desk&&pressed>=0&&GetCapture()==h) SetCursor(LoadCursorW(NULL,MAKEINTRESOURCEW(32646)));
        return 0;
    case WM_SYSKEYDOWN: if(w!=VK_RETURN) break;
    case WM_KEYDOWN:
        if(h==d->desk) item_key(h,(int)(d-displays),w);
        return 0;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_LBUTTONDBLCLK: {
        POINT p={GET_X_LPARAM(l),GET_Y_LPARAM(l)};
        if(h==d->rail) click_rail(d,p,m);
        else item_mouse(h,d,p,m);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PRINT: case WM_PRINTCLIENT: {
        HDC dc=(HDC)w;
        RECT r; GetClientRect(h,&r); SetBkMode(dc,TRANSPARENT);
        if(h==d->rail) paint_rail(d,dc,r); else paint_desktop(d,dc,r);
        return TRUE;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC target=BeginPaint(h,&ps);
        RECT r; GetClientRect(h,&r);
        HDC dc=CreateCompatibleDC(target);
        HBITMAP bitmap=CreateCompatibleBitmap(target,r.right,r.bottom);
        if(dc&&bitmap) {
            HGDIOBJ old=SelectObject(dc,bitmap);
            SetBkMode(dc,TRANSPARENT);
            if(d->rail==h) paint_rail(d,dc,r); else paint_desktop(d,dc,r);
            BitBlt(target,0,0,r.right,r.bottom,dc,0,0,SRCCOPY);
            SelectObject(dc,old);
        }
        if(bitmap) DeleteObject(bitmap);
        if(dc) DeleteDC(dc);
        EndPaint(h,&ps); return 0;
    }
    }
    return DefWindowProcW(h,m,w,l);
}
static BOOL CALLBACK add_display(HMONITOR monitor,HDC dc,LPRECT bounds,LPARAM arg) {
    if(ndisplays==MAX_DISPLAYS) return FALSE;
    MONITORINFOEXW mi={.cbSize=sizeof(mi)};
    if(!GetMonitorInfoW(monitor,(MONITORINFO*)&mi)) return FALSE;
    if(mi.dwFlags&MONITORINFOF_PRIMARY) primary=ndisplays;
    Display *d=&displays[ndisplays++];
    wcscpy(d->device,mi.szDevice);
    d->bounds=mi.rcMonitor;
    d->monitor=monitor;
    RECT a=d->bounds;
    int w=a.right-a.left,h=a.bottom-a.top;
    d->desk=CreateWindowExW(WS_EX_TOOLWINDOW,L"WinBloodSurface",L"WinBlood Desktop",WS_POPUP,
        a.left,a.top,w,h,NULL,NULL,module,d);
    if(!d->desk) return FALSE;
    d->dpi=GetDpiForWindow(d->desk);
    d->h=px(d,wb.height);
    // Windows caps maximized frames at rcWork even on a separate desktop.
    // Cover any larger bottom reservation without changing Explorer's work area.
    int reserved=a.bottom-mi.rcWork.bottom;
    if(reserved>d->h&&reserved<h) d->h=reserved;
    d->regular=CreateFontW(-px(d,14),0,0,0,400,0,0,0,1,0,0,5,0,L"Segoe UI");
    d->strong=CreateFontW(-px(d,15),0,0,0,600,0,0,0,1,0,0,5,0,L"Segoe UI");
    d->symbol=wb_symbols(px(d,18));
    d->rail=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST|WS_EX_NOACTIVATE,(mi.dwFlags&MONITORINFOF_PRIMARY)?L"Shell_TrayWnd":L"WinBloodSurface",L"WinBlood Taskbar",
        WS_POPUP,a.left,a.bottom-d->h,w,d->h,NULL,NULL,module,d);
    if(!d->rail) return FALSE;
    SetWindowPos(d->desk,HWND_BOTTOM,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW|SWP_NOACTIVATE);
    // refresh shows the rail after checking for fullscreen games.
    return TRUE;
}
static void release_displays(void) {
    cancel_banners(0);
    if(start) ShowWindow(start,SW_HIDE);
    if(edit) SendMessageW(edit,WM_SETFONT,(WPARAM)GetStockObject(DEFAULT_GUI_FONT),FALSE);
    if(calendar) ShowWindow(calendar,SW_HIDE);
    for(int i=0;i<ndisplays;i++) {
        Display *d=&displays[i];
        DestroyWindow(d->rail); DestroyWindow(d->desk);
        DeleteObject(d->regular); DeleteObject(d->strong); DeleteObject(d->symbol);
    }
    ZeroMemory(displays,sizeof(displays));
    ndisplays=primary=0;
}
static int rebuild(void) {
    release_displays();
    if(!EnumDisplayMonitors(NULL,NULL,add_display,0)||!ndisplays) return 0;
    current=&displays[primary];
    layout_items();
    refresh();
    return 1;
}
static Display *cursor_display(void) {
    POINT p; GetCursorPos(&p);
    HMONITOR mon=MonitorFromPoint(p,MONITOR_DEFAULTTOPRIMARY);
    for(int i=0;i<ndisplays;i++) if(displays[i].monitor==mon) return &displays[i];
    return &displays[primary];
}
static int switchable,keys_bound;
static int bind_keys(int enable) {
    if(enable==keys_bound) return 1;
    if(!enable) {
        for(int i=1;i<=18;i++) UnregisterHotKey(control,i);
        keys_bound=0;
        return 1;
    }
    if(!RegisterHotKey(control,1,WB_MODS,VK_BACK)) return 0;
    UINT keys[]={VK_SPACE,'T','D','E','F','I','M'};
    for(int i=0;i<7;i++) RegisterHotKey(control,i+2,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,keys[i]);
    RegisterHotKey(control,9,MOD_ALT|MOD_NOREPEAT,VK_SPACE);
    UINT snap[]={VK_LEFT,VK_RIGHT,VK_UP,VK_DOWN,'N'};
    for(int i=0;i<5;i++) RegisterHotKey(control,i+10,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,snap[i]);
    RegisterHotKey(control,18,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,'B');
    RegisterHotKey(control,17,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,'W');
    RegisterHotKey(control,16,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,'V');
    RegisterHotKey(control,15,MOD_CONTROL|MOD_NOREPEAT,VK_ESCAPE);
    keys_bound=1;
    return 1;
}
static LRESULT CALLBACK guardian_proc(HWND h,UINT m,WPARAM w,LPARAM l) {
    if(switchable&&m==WB_KEYS) {
        if(!w) {
            ShowWindow(start,SW_HIDE);
            ShowWindow(calendar,SW_HIDE);
            cancel_banners(0);
        }
        return bind_keys(w!=0);
    }
    // Block only a disposable test host, never the interactive desktop.
    if(testing==3&&m==WM_APP+97) { Sleep(15000); return 0; }
    if(testing&&m==WM_APP+96) {
        if(w==(WPARAM)-1) return ndisplays;
        if((int)w>=0&&(int)w<ndisplays) {
            if(IsWindowVisible(start)) ShowWindow(start,SW_HIDE);
            toggle_start(&displays[(int)w]);
            return 1;
        }
        return 0;
    }
    if(testing&&m==WM_APP+99) {
        int groups=0;
        for(int i=0;i<ntasks;i++) if(tasks[i].group_size) groups++;
        return groups;
    }
    if(testing&&m==WM_APP+98) return MAKELONG(ntasks,nicons);
    if(shell_msg&&m==shell_msg) { queue_tasks(); return 0; }
    switch(m) {
    case WM_SETTINGCHANGE: case WM_THEMECHANGED: case WM_SYSCOLORCHANGE: case 0x0320:
        if(wb_refresh_colors()||(m==WM_SETTINGCHANGE&&w==SPI_SETWORKAREA)) request_rebuild();
        return 0;
    case WM_DISPLAYCHANGE: request_rebuild(); return 0;
    case WM_CLIPBOARDUPDATE: clip_pending=listening; return 0;
    case APPS_READY:
        if(InterlockedCompareExchange(&scan_running,0,2)==2) {
            AppCatalog *fresh=InterlockedExchangePointer(&incoming,NULL);
            if(fresh) { free(packages); packages=fresh; command=CMD_CATALOG; }
        }
        return 0;
    case WM_TIMECHANGE: redraw(); return 0;
    case WM_TIMER:
        if(w==5) { KillTimer(h,5); request_apps(); command=CMD_CATALOG; }
        if(w==1) redraw();
        if(w==4) { KillTimer(h,4); fit_apps(GetForegroundWindow()); }
        if(w==2) { KillTimer(h,2); refresh_pending=0; refresh(); }
        if(w==3) { KillTimer(h,3); rebuild_pending=0; command=CMD_THEME; }
        return 0;
    case WM_HOTKEY:
        current=cursor_display();
        if(w==1) {
            EndMenu();
            if(!switchable||!signal_switch(WB_PARK)) stopping=1;
            return 0;
        }
        if(w>=10&&w<=14) {
            HWND active=GetForegroundWindow();
            for(int i=0;i<ntasks;i++) if(tasks[i].h==active&&valid(&tasks[i])) {
                snapshot[0]=tasks[i];
                for(int m=0;m<ndisplays;m++) if(displays[m].monitor==tasks[i].monitor) current=&displays[m];
                if(w==10||w==11) wb_bar_place(0,w==10?0:5000,0,w==10?5000:10000,10000);
                if(w==12) wb_bar_place(0,0,0,10000,10000);
                if(w==13) ShowWindowAsync(active,SW_MINIMIZE);
                if(w==14) {
                    current=&displays[(current-displays+1)%ndisplays];
                    wb_bar_place(0,0,0,10000,10000); queue_tasks();
                }
                break;
            }
        }
        if(w==18) tray_menu(current,(POINT){current->bounds.right-px(current,200),current->bounds.bottom-current->h},2);
        if(w==17) switch_window(current);
        if(w==16) command=CMD_CLIP_MENU;
        if(w==7) command=CMD_ENTRY+4;
        if(w==8) command=CMD_ENTRY+2;
        if(w==9) command=CMD_ENTRY+1;
        if(w==2||w==15) toggle_start(current);
        if(w==3) command=CMD_TILE;
        if(w==4) show_desktop(current);
        if(w==5) command=CMD_ENTRY;
        if(w==6) command=CMD_ENTRY+1;
        return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION: if(!w) return 0;
    case WM_CLOSE: EndMenu(); stopping=1; return 0;
    }
    return DefWindowProcW(h,m,w,l);
}

static int register_class(LPCWSTR name,WNDPROC proc) {
    WNDCLASSEXW wc={.cbSize=sizeof(wc),.hInstance=module,.lpszClassName=name,
        .lpfnWndProc=proc,.style=CS_DBLCLKS,.hCursor=LoadCursorW(NULL,MAKEINTRESOURCEW(32512))};
    wb_class_icons(&wc);
    return RegisterClassExW(&wc)!=0;
}
static int smoke(void) {
    const char text[]="A&B\n\xc3\xa9";
    HGLOBAL data=clip_text(text,sizeof(text)-1);
    WCHAR *s=data?GlobalLock(data):NULL;
    if(!s||wcscmp(s,L"A&B\n\u00e9")) return 14;
    GlobalUnlock(data); GlobalFree(data);
    if(wb_bar_clip_item(text,sizeof(text)-1,1)||GetMenuItemCount(clips)!=1||
       !(GetMenuState(clip_pins,200,MF_BYCOMMAND)&MF_CHECKED)) return 15;
    WCHAR label[80];
    if(!GetMenuStringW(clips,100,label,80,MF_BYCOMMAND)||wcscmp(label,L"A\uff06B \u00e9")) return 16;
    if(wb_bar_clip_menu()||clip_count||clips||listening) return 17;
    if(ndisplays!=GetSystemMetrics(SM_CMONITORS)) return 1;
    Recent recents[20]; int recent_count=0;
    for(DWORD i=0;i<25;i++) recent_insert(recents,&recent_count,L"Example.lnk",(FILETIME){i,0});
    if(recent_count!=20||recents[0].modified.dwLowDateTime!=24||recents[19].modified.dwLowDateTime!=5) return 32;
    // Synthetic icons exercise placement without opening or moving a user's files.
    nshortcuts=2;
    layout_items();
    if(shortcuts[0].display!=primary||shortcuts[1].display!=primary) return 18;
    select_item(0);
    item_key(current->desk,primary,VK_DOWN);
    if(chosen!=1||!place_item(1,primary,0,0,1)||shortcuts[0].row!=1) return 19;
    int target=(primary+1)%ndisplays;
    if(!place_item(0,target,0,2,1)||shortcuts[0].display!=target||place_item(0,target,-1,0,1)) return 20;
    refresh_desktop();
    for(int i=0;i<ndisplays;i++) {
        Display *d=&displays[i];
        RECT desk,rail;
        UpdateWindow(d->desk); UpdateWindow(d->rail);
        if(!GetWindowRect(d->desk,&desk)||!GetWindowRect(d->rail,&rail)||!EqualRect(&desk,&d->bounds)
           ||rail.bottom!=desk.bottom||rail.top!=desk.bottom-d->h||rail.left!=desk.left||rail.right!=desk.right) return 2;
    }
    POINT start_point={current->start.left+1,current->start.top+1};
    click_rail(current,start_point,WM_LBUTTONDOWN);
    click_rail(current,start_point,WM_LBUTTONUP);
    if(!IsWindowVisible(start)) return 24;
    pins[0]=0; npins=1; redraw(); UpdateWindow(current->rail);
    if(IsRectEmpty(&current->pinned[0])) return 25;
    click_rail(current,(POINT){current->pinned[0].left+1,current->pinned[0].top+1},WM_LBUTTONDOWN);
    if(command!=CMD_ENTRY) return 26;
    command=0; npins=0; redraw();
    SetWindowTextW(edit,L"manager task");
    UpdateWindow(start);
    if(!matches||filtered[0]!=2) return 3;
    choose(0);
    if(command!=CMD_ENTRY+2) return 4;
    command=0;
    HWND sample=CreateWindowExW(0,L"STATIC",L"Test window",WS_OVERLAPPEDWINDOW|WS_VISIBLE,
        current->bounds.left+50,current->bounds.top+50,300,200,NULL,NULL,module,NULL);
    refresh();
    if(!sample||wb_bar_task_count()!=1||snapshot[0].h!=sample) return 5;
    if(wb_bar_place(0,0,0,5000,10000)) return 6;
    RECT a;
    if(!GetWindowRect(sample,&a)) return 7;
    RECT pad=frame_padding(sample,current,a);
    if(a.left+pad.left!=current->bounds.left||a.bottom-pad.bottom!=work_rect(current).bottom) return 7;
    NOTIFYICONDATAW tray={.cbSize=sizeof(tray),.hWnd=sample,.uID=41,.uFlags=NIF_ICON|NIF_MESSAGE|NIF_TIP,
        .uCallbackMessage=WM_APP+17,.hIcon=LoadIconW(NULL,MAKEINTRESOURCEW(32512))};
    wcscpy(tray.szTip,L"Test");
    if(!Shell_NotifyIconW(NIM_ADD,&tray)||nicons!=1||!icons[0].image) return 8;
    wcscpy(tray.szTip,L"Update");
    if(!Shell_NotifyIconW(NIM_MODIFY,&tray)||nicons!=1||wcscmp(icons[0].tip,L"Update")) return 9;
    TrayWire packet={.magic=0x34753423,.size=sizeof(TrayWire)-8,.owner=HandleToULong(sample),
        .action=NIM_ADD,.flags=NIF_GUID|NIF_MESSAGE,.message=WM_APP+19,.guid={0x12345678},.id=99};
    COPYDATASTRUCT payload={1,sizeof(packet),&packet};
    if(!notification(sample,&payload)||nicons!=2) return 33;
    packet.owner=0;packet.flags=NIF_GUID;packet.action=NIM_SETVERSION;packet.version=NOTIFYICON_VERSION;
    if(!notification(NULL,&payload)||icons[1].pid!=GetCurrentProcessId()) return 34;
    notify_click(1,WM_LBUTTONUP,(POINT){0,0});
    MSG raw;
    if(!PeekMessageW(&raw,sample,WM_APP+19,WM_APP+19,PM_REMOVE)||raw.lParam!=WM_LBUTTONUP||
       !PeekMessageW(&raw,sample,WM_APP+19,WM_APP+19,PM_REMOVE)||raw.lParam!=NIN_SELECT) return 35;
    packet.action=NIM_DELETE;
    if(!notification(NULL,&payload)||nicons!=1) return 36;
    tray.uVersion=NOTIFYICON_VERSION_4;
    if(!Shell_NotifyIconW(NIM_SETVERSION,&tray)) return 12;
    notify_click(0,WM_RBUTTONUP,(POINT){19,23});
    MSG event;
    if(!PeekMessageW(&event,sample,WM_APP+17,WM_APP+17,PM_REMOVE)||LOWORD(event.lParam)!=WM_RBUTTONUP) return 31;
    if(!PeekMessageW(&event,sample,WM_APP+17,WM_APP+17,PM_REMOVE)||HIWORD(event.lParam)!=41||
       LOWORD(event.lParam)!=WM_CONTEXTMENU||event.wParam!=MAKEWPARAM(19,23)) return 13;
    tray.uFlags=NIF_INFO;
    wcscpy(tray.szInfoTitle,L"Files");
    wcscpy(tray.szInfo,L"Two items copied");
    if(!Shell_NotifyIconW(NIM_MODIFY,&tray)||!queued||!IsWindowVisible(banner)) return 27;
    UpdateWindow(banner);
    if(!PeekMessageW(&event,sample,WM_APP+17,WM_APP+17,PM_REMOVE)||LOWORD(event.lParam)!=NIN_BALLOONSHOW) return 28;
    SendMessageW(banner,WM_LBUTTONUP,0,MAKELPARAM(15,45));
    if(queued||!PeekMessageW(&event,sample,WM_APP+17,WM_APP+17,PM_REMOVE)||LOWORD(event.lParam)!=NIN_BALLOONUSERCLICK) return 29;
    if(tray_user_action(NIN_BALLOONSHOW)||tray_user_action(NIN_BALLOONHIDE)||
       tray_user_action(NIN_BALLOONTIMEOUT)||!tray_user_action(NIN_BALLOONUSERCLICK)) return 39;
    displays[target].fullscreen=sample;
    if(!Shell_NotifyIconW(NIM_MODIFY,&tray)||queued||IsWindowVisible(banner)||
        !PeekMessageW(&event,sample,WM_APP+17,WM_APP+17,PM_REMOVE)||LOWORD(event.lParam)!=NIN_BALLOONHIDE) return 40;
    displays[target].fullscreen=NULL;
    quiet=1;
    if(!Shell_NotifyIconW(NIM_MODIFY,&tray)||queued||!PeekMessageW(&event,sample,WM_APP+17,WM_APP+17,PM_REMOVE)||
        LOWORD(event.lParam)!=NIN_BALLOONHIDE) return 30;
    quiet=0;
    if(!Shell_NotifyIconW(NIM_MODIFY,&tray)||!queued) return 31;
    if(!Shell_NotifyIconW(NIM_DELETE,&tray)||nicons||queued||IsWindowVisible(banner)) return 10;
    nnotices=0;
    DestroyWindow(sample);
    for(int i=0;i<ndisplays;i++) {
        Display *d=&displays[i];
        RECT work=work_rect(d),rail;
        sample=CreateWindowExW(0,L"STATIC",L"Maximize test",WS_OVERLAPPEDWINDOW|WS_VISIBLE,
            work.left+50,work.top+50,300,200,NULL,NULL,module,NULL);
        if(!sample||!GetWindowRect(d->rail,&rail)||GetDpiForWindow(sample)!=d->dpi) return 36;
        ShowWindow(sample,SW_MAXIMIZE);
        refresh();
        for(int delta=-48;delta<=48;delta+=96) {
            if(!GetWindowRect(sample,&a)) return 37;
            SetWindowPos(sample,NULL,a.left,a.top,a.right-a.left,rail.top-a.top+delta,SWP_NOZORDER|SWP_NOACTIVATE);
            DwmFlush();
            fit_apps(sample);
            DwmFlush();
            if(!GetWindowRect(sample,&a)) return 38;
            int gap=rail.top-(a.bottom-frame_padding(sample,d,a).bottom);
            fprintf(stderr,"Monitor %d dpi=%d initial offset=%d final gap=%d px\n",i,d->dpi,delta,gap);
            if(gap) return 21;
        }
        DestroyWindow(sample);
    }
    RECT area=current->bounds;
    HWND game=CreateWindowExW(0,L"STATIC",L"Fullscreen",WS_POPUP|WS_VISIBLE,
        area.left,area.top,area.right-area.left,area.bottom-area.top,NULL,NULL,module,NULL);
    refresh(); fit_apps(game);
    if(!game||IsWindowVisible(current->rail)) return 22;
    fit_apps(NULL);
    if(IsWindowVisible(current->rail)) return 32;
    current->hold_until=0;
    fit_apps(NULL);
    if(!IsWindowVisible(current->rail)) return 23;
    DestroyWindow(game);
    if(!rebuild()) return 11;
    return 0;
}

int32_t wb_bar_host_init(uint32_t parent,uint8_t mode) {
    testing=mode>=1&&mode<=3?mode:0;
    if(!wb_attach(parent,mode)||builtin||nentries<13) return -1;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    OleInitialize(NULL);
    INITCOMMONCONTROLSEX ic={sizeof(ic),ICC_DATE_CLASSES|ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&ic);
    module=GetModuleHandleW(NULL);
    if(FindWindowW(L"Shell_TrayWnd",NULL)||!register_class(L"Shell_TrayWnd",surface_proc)||!register_class(L"WinBloodControl",guardian_proc)||!register_class(L"WinBloodSurface",surface_proc)||
       !register_class(L"WinBloodStart",popup_proc)||!register_class(L"WinBloodBanner",banner_proc)) return -1;
    banner=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST|WS_EX_NOACTIVATE,L"WinBloodBanner",L"WinBlood Notification",WS_POPUP,
        0,0,0,0,NULL,NULL,module,NULL);
    if(!banner) return -1;
    control=CreateWindowExW(WS_EX_TOOLWINDOW,L"WinBloodControl",L"WinBlood",WS_POPUP,0,0,0,0,NULL,NULL,module,NULL);
    if(!control) return -1;
    start=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST,L"WinBloodStart",L"Start",WS_POPUP|WS_CLIPCHILDREN,
        0,0,0,0,NULL,NULL,module,NULL);
    if(!start) return -1;
    edit=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL,0,0,0,0,start,NULL,module,NULL);
    if(!edit) return -1;
    SendMessageW(edit,EM_SETLIMITTEXT,150,0);
    SendMessageW(edit,EM_SETCUEBANNER,TRUE,(LPARAM)L"Find apps and settings");
    old_edit=(WNDPROC)SetWindowLongPtrW(edit,GWLP_WNDPROC,(LONG_PTR)search_proc);
    calendar=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST,MONTHCAL_CLASSW,L"",WS_POPUP,
        0,0,300,220,NULL,NULL,module,NULL);
    if(!calendar||!old_edit) return -1;
    SetWindowSubclass(calendar,calendar_proc,1,0);
    builtin=nentries;
    catalog();
    for(int i=0;i<2;i++) {
        if(FAILED(SHGetFolderPathW(NULL,i?CSIDL_COMMON_DESKTOPDIRECTORY:CSIDL_DESKTOPDIRECTORY,NULL,0,folders[i]))) continue;
        directory_watch[i]=FindFirstChangeNotificationW(folders[i],FALSE,FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_DIR_NAME);
        if(directory_watch[i]==INVALID_HANDLE_VALUE) directory_watch[i]=NULL;
    }
    for(int i=0;i<2;i++) {
        WCHAR dir[MAX_PATH];
        if(FAILED(SHGetFolderPathW(NULL,i?CSIDL_COMMON_PROGRAMS:CSIDL_PROGRAMS,NULL,0,dir))) continue;
        HANDLE watch=FindFirstChangeNotificationW(dir,TRUE,FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_DIR_NAME);
        if(watch!=INVALID_HANDLE_VALUE) directory_watch[2+i]=watch;
    }
    refresh_desktop();
    if(!rebuild()) return -1;
    if(mode==4) { open_package=request_package; primary_catalog=1; request_apps(); }
    switchable=mode==WB_SWITCHER;
    if(testing) {
        int failure=smoke();
        if(failure) { fprintf(stderr,"desktop smoke failed at %d\n",failure); return -1; }
    } else if(!switchable&&mode!=5&&!bind_keys(1)) return -1;
    shell_msg=RegisterWindowMessageW(L"SHELLHOOK");
    RegisterShellHookWindow(control);
    DWORD low[]={EVENT_SYSTEM_FOREGROUND,EVENT_SYSTEM_MINIMIZESTART,EVENT_OBJECT_DESTROY,EVENT_OBJECT_NAMECHANGE,EVENT_SYSTEM_MOVESIZEEND,EVENT_OBJECT_LOCATIONCHANGE};
    DWORD high[]={EVENT_SYSTEM_FOREGROUND,EVENT_SYSTEM_MINIMIZEEND,EVENT_OBJECT_HIDE,EVENT_OBJECT_NAMECHANGE,EVENT_SYSTEM_MOVESIZEEND,EVENT_OBJECT_LOCATIONCHANGE};
    for(int i=0;i<ARRAYSIZE(hooks);i++) hooks[i]=SetWinEventHook(low[i],high[i],NULL,changed,0,0,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS);
    SetTimer(control,1,30000,NULL);
    if(!testing) PostMessageW(HWND_BROADCAST,RegisterWindowMessageW(L"TaskbarCreated"),0,0);
    return wb_ready(parent)?0:-1;
}

uint32_t wb_bar_host_next(void) {
    while(!stopping&&!command&&!group_pending&&!clip_pending) {
        HANDLE handles[1+ARRAYSIZE(directory_watch)]={wb_guard_handle()};
        int count=1;
        for(int i=0;i<ARRAYSIZE(directory_watch);i++) if(directory_watch[i]) handles[count++]=directory_watch[i];
        DWORD rc=MsgWaitForMultipleObjectsEx(count,handles,INFINITE,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        if(rc==WAIT_OBJECT_0||rc==WAIT_FAILED) break;
        if(rc<WAIT_OBJECT_0+count) {
            HANDLE change=handles[rc-WAIT_OBJECT_0];
            int programs=change==directory_watch[2]||change==directory_watch[3];
            if(!FindNextChangeNotification(change)) {
                FindCloseChangeNotification(change);
                for(int i=0;i<ARRAYSIZE(directory_watch);i++) if(directory_watch[i]==change) directory_watch[i]=NULL;
            }
            if(programs) SetTimer(control,5,250,NULL);
            else refresh_desktop();
        }
        MSG msg;
        while(!command&&!stopping&&PeekMessageW(&msg,NULL,0,0,PM_REMOVE)) {
            if(msg.message==WM_QUIT) { stopping=1; break; }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
    }
    if(clip_pending&&!command&&!stopping) {
        clip_pending=FALSE;
        return CMD_CLIP_READ;
    }
    if(group_pending&&!command&&!stopping) {
        group_pending=0;
        redraw();
        return CMD_GROUP;
    }
    uint32_t id=command; command=0;
    return stopping?0:id;
}
int32_t wb_bar_execute(uint32_t id) {
    if(id==CMD_THEME) {
        catalog(); refresh_desktop();
        if(!rebuild()) stopping=1;
    } else if(id==CMD_CATALOG) {
        npins=0;
        catalog();
    } else if(id==CMD_PIN) filter_start();
    else if(id>=CMD_ENTRY&&id-CMD_ENTRY<(UINT)nentries) {
        Entry *e=&entries[id-CMD_ENTRY];
        if(!launch(e)) {
            WCHAR message[1500],detail[320]={0};
            HRESULT hr=FAILED(launch_error)?launch_error:HRESULT_FROM_WIN32(GetLastError());
            if(SUCCEEDED(hr)) hr=E_FAIL;
            FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,NULL,hr,0,detail,ARRAYSIZE(detail),NULL);
            StringCchPrintfW(message,ARRAYSIZE(message),L"Could not open %ls (0x%08lX).\n%ls\n%ls",e->name,hr,detail,e->path);
            MessageBoxW(NULL,message,L"Start",MB_ICONWARNING);
        }
    }
    return 0;
}
int32_t wb_bar_host_close(void) {
    for(int i=0;i<ARRAYSIZE(hooks);i++) if(hooks[i]) UnhookWinEvent(hooks[i]);
    stop_clips();
    bind_keys(0);
    DeregisterShellHookWindow(control);
    for(int i=0;i<ARRAYSIZE(directory_watch);i++) if(directory_watch[i]) FindCloseChangeNotification(directory_watch[i]);
    release_displays();
    DestroyWindow(banner); DestroyWindow(calendar); DestroyWindow(start); DestroyWindow(control);
    while(nicons) remove_icon(nicons-1);
    free(packages);
    free(entries);
    wb_detach();
    OleUninitialize();
    return 0;
}
