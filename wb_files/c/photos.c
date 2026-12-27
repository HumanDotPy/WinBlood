#define _CRT_SECURE_NO_WARNINGS
#include "../../wb_native/c/theme.h"
#include "../../wb_native/c/path.h"
#include <dwmapi.h>
#include <commdlg.h>
#include <windowsx.h>
#include <stdio.h>
#include <stdlib.h>

// GDI+ flat API. A single decoded image lives until navigation or close.
typedef struct { UINT version; void *debug; BOOL thread,codecs; } Startup;
typedef struct { ULONG id,length; WORD type; void *value; } Property;
#define GP(name,...) __declspec(dllimport) int WINAPI name(__VA_ARGS__)
GP(GdiplusStartup,ULONG_PTR*,const Startup*,void*);
__declspec(dllimport) void WINAPI GdiplusShutdown(ULONG_PTR);
GP(GdipLoadImageFromFile,const WCHAR*,void**);
GP(GdipDisposeImage,void*);
GP(GdipGetImageWidth,void*,UINT*);
GP(GdipGetImageHeight,void*,UINT*);
GP(GdipCreateFromHDC,HDC,void**);
GP(GdipDeleteGraphics,void*);
GP(GdipDrawImageRectI,void*,void*,int,int,int,int);
GP(GdipSetInterpolationMode,void*,int);
GP(GdipImageRotateFlip,void*,int);
GP(GdipGetPropertyItemSize,void*,UINT,UINT*);
GP(GdipGetPropertyItem,void*,UINT,UINT,Property*);
GP(GdipImageGetFrameCount,void*,const GUID*,UINT*);
GP(GdipImageSelectActiveFrame,void*,const GUID*,UINT);

static const GUID timeline={0x6aedbd6d,0x3fb5,0x418a,{0x83,0xa6,0x7f,0x45,0x22,0x9d,0xc8,0x72}};
static HWND viewer;
static HFONT font;
static ULONG_PTR token;
static WCHAR path[4096],caption[4608];
static void *picture;
static Property *delays;
static UINT width,height,frames,frame;
static int action,full,pan_x,pan_y;
static POINT drag;
static double zoom;
static WINDOWPLACEMENT normal={sizeof(normal)};

static void unload(void) {
    if(viewer) KillTimer(viewer,1);
    if(picture) GdipDisposeImage(picture);
    picture=NULL;
    free(delays); delays=NULL; frames=frame=0;
    zoom=0; pan_x=pan_y=0;
}
static Property *property(UINT id) {
    UINT size=0;
    if(GdipGetPropertyItemSize(picture,id,&size)||size<sizeof(Property)||size>1048576) return NULL;
    Property *p=malloc(size);
    if(!p||GdipGetPropertyItem(picture,id,size,p)||!p->value) { free(p); return NULL; }
    return p;
}
static void animate(void) {
    if(frames<2||IsIconic(viewer)) return;
    UINT delay=100;
    if(delays&&delays->type==4&&frame<delays->length/4) {
        UINT ticks=((UINT*)delays->value)[frame];
        if(ticks>=2&&ticks<=6000) delay=ticks*10;
    }
    SetTimer(viewer,1,delay,NULL);
}
static void load(void) {
    unload();
    if(GdipLoadImageFromFile(path,&picture)||!picture) { unload(); return; }
    Property *orientation=property(0x112);
    if(orientation&&orientation->type==3&&orientation->length>=2) {
        WORD o=*(WORD*)orientation->value;
        int transform[]={0,0,4,2,6,5,1,7,3};
        if(o>1&&o<=8) GdipImageRotateFlip(picture,transform[o]);
    }
    free(orientation);
    if(GdipGetImageWidth(picture,&width)||GdipGetImageHeight(picture,&height)||
       !width||!height||width>100000||height>100000||(UINT64)width*height>160000000) { unload(); return; }
    if(!GdipImageGetFrameCount(picture,&timeline,&frames)&&frames>1) {
        delays=property(0x5100);
        animate();
    }
}
static void fullscreen(HWND h) {
    if(!full) {
        MONITORINFO mi={.cbSize=sizeof(mi)};
        if(!GetMonitorInfoW(MonitorFromWindow(h,MONITOR_DEFAULTTONEAREST),&mi)) return;
        GetWindowPlacement(h,&normal);
        RECT a=mi.rcMonitor;
        full=1;
        SetWindowLongPtrW(h,GWL_STYLE,WS_POPUP|WS_VISIBLE);
        SetWindowPos(h,HWND_TOP, a.left,a.top,a.right-a.left,a.bottom-a.top,SWP_FRAMECHANGED);
    } else {
        full=0;
        SetWindowLongPtrW(h,GWL_STYLE,WS_OVERLAPPEDWINDOW|WS_VISIBLE);
        SetWindowPlacement(h,&normal);
        SetWindowPos(h,NULL,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_FRAMECHANGED);
    }
}
static double scale(HWND h) {
    RECT r; GetClientRect(h,&r);
    if(!picture||!width||!height) return 1;
    double x=(double)r.right/width,y=(double)(r.bottom-(full?0:42))/height;
    double fit=x<y?x:y;
    return zoom>0?zoom:fit>1?1:fit>0?fit:0.01;
}
static void draw(HWND h,HDC dc,RECT r) {
    HDC mem=wb_begin_frame(h,dc,r.right,r.bottom);
    if(!mem) return;
    SetDCBrushColor(mem,wb.bg);
    FillRect(mem,&r,GetStockObject(DC_BRUSH));
    SetBkMode(mem,TRANSPARENT);
    HGDIOBJ old=SelectObject(mem,font);
    int usable=r.bottom-(full?0:42);
    double factor=scale(h);
    if(picture) {
        int w=(int)(width*factor+0.5),ht=(int)(height*factor+0.5);
        void *g=NULL;
        if(!GdipCreateFromHDC(mem,&g)) {
            GdipSetInterpolationMode(g,7);
            GdipDrawImageRectI(g,picture,(r.right-w)/2+pan_x,(usable-ht)/2+pan_y,w,ht);
            GdipDeleteGraphics(g);
        }
    } else {
        SetTextColor(mem,wb.muted);
        DrawTextW(mem,L"Unable to open image. Press O to choose another.",-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    }
    if(!full) {
        RECT strip={0,usable,r.right,r.bottom};
        SetDCBrushColor(mem,wb.surface); FillRect(mem,&strip,GetStockObject(DC_BRUSH));
        strip.left=16; strip.right-=16;
        SetTextColor(mem,wb.accent);
        WCHAR info[96];
        swprintf(info,96,L"%u × %u    %.0f%%",picture?width:0,picture?height:0,factor*100);
        DrawTextW(mem,info,-1,&strip,DT_SINGLELINE|DT_VCENTER);
        strip.left+=180;
        SetTextColor(mem,wb.text);
        DrawTextW(mem,L"←  →   Browse      O   Open      0   Fit      1   Actual      R   Rotate      F11   Full screen",-1,&strip,
            DT_SINGLELINE|DT_RIGHT|DT_VCENTER|DT_END_ELLIPSIS);
    }
    SelectObject(mem,old);
    wb_finish_frame(h,dc,mem,r.right,r.bottom);
}
static LRESULT CALLBACK photo_proc(HWND h,UINT m,WPARAM w,LPARAM l) {
    switch(m) {
    case WM_TIMER:
        if(w==1&&frames>1) {
            KillTimer(h,1);
            frame=(frame+1)%frames;
            GdipImageSelectActiveFrame(picture,&timeline,frame);
            InvalidateRect(h,NULL,FALSE);
            animate();
        }
        return 0;
    case WM_SIZE:
        if(w==SIZE_MINIMIZED) KillTimer(h,1); else animate();
        InvalidateRect(h,NULL,FALSE); return 0;
    case WM_LBUTTONDBLCLK: fullscreen(h); return 0;
    case WM_LBUTTONDOWN: drag=(POINT){GET_X_LPARAM(l),GET_Y_LPARAM(l)}; SetCapture(h); return 0;
    case WM_LBUTTONUP: ReleaseCapture(); return 0;
    case WM_MOUSEMOVE:
        if(GetCapture()==h) {
            POINT p={GET_X_LPARAM(l),GET_Y_LPARAM(l)};
            pan_x+=p.x-drag.x; pan_y+=p.y-drag.y; drag=p;
            InvalidateRect(h,NULL,FALSE);
        }
        return 0;
    case WM_MOUSEWHEEL: {
        static int carry;
        int steps=wb_wheel_steps(&carry,w);
        if(!steps) return 0;
        zoom=scale(h);
        while(steps>0) { zoom*=1.10; steps--; }
        while(steps<0) { zoom/=1.10; steps++; }
        if(zoom>16) zoom=16;
        if(zoom<0.01) zoom=0.01;
        InvalidateRect(h,NULL,FALSE); return 0;
    }
    case WM_KEYDOWN:
        if(w==VK_LEFT||w==VK_RIGHT||w=='O') { action=w==VK_LEFT?1:w==VK_RIGHT?2:3; return 0; }
        if(w==VK_F11||(w==VK_ESCAPE&&full)) { fullscreen(h); return 0; }
        if(w==VK_ESCAPE) { action=0; return 0; }
        if(w=='R'&&picture&&frames<=1&&!GdipImageRotateFlip(picture,1)) {
            UINT swap=width; width=height; height=swap;
            w='0';
        }
        if(w=='0'||w=='1') { zoom=w=='1'?1:0; pan_x=pan_y=0; InvalidateRect(h,NULL,FALSE); }
        return 0;
    case WM_CLOSE: action=0; return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SETTINGCHANGE: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case 0x0320:
            if(wb_refresh_colors()) {

                RedrawWindow(h,NULL,NULL,RDW_INVALIDATE|RDW_ALLCHILDREN);
            }
            break;
        case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc=BeginPaint(h,&ps);
        RECT r; GetClientRect(h,&r); draw(h,dc,r);
        EndPaint(h,&ps); return 0;
    }
    }
    return DefWindowProcW(h,m,w,l);
}
static void close_viewer(void) {
    unload();
    if(viewer) { wb_drop_frame(viewer); DestroyWindow(viewer); viewer=NULL; }
    if(font) { DeleteObject(font); font=NULL; }
    if(token) { GdiplusShutdown(token); token=0; }
}
int32_t wb_files_pick_photo(char *buf,size_t cap) {
    WCHAR file[4096]={0};
    OPENFILENAMEW pick={.lStructSize=sizeof(pick),.hwndOwner=viewer,.lpstrFile=file,.nMaxFile=4096,
        .lpstrFilter=L"Images\0*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.tif;*.tiff\0\0",.Flags=OFN_FILEMUSTEXIST|OFN_NOCHANGEDIR};
    if(!GetOpenFileNameW(&pick)) {
        if(!viewer) return 0;
        wcscpy(file,path);
    }
    return WideCharToMultiByte(CP_UTF8,0,file,(int)wcslen(file),buf,(int)cap,NULL,NULL);
}
int32_t wb_files_photo(const char *file,size_t len,uint64_t position,uint64_t count) {
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,file,(int)len,path,4095);
    if(!n) { close_viewer(); return -1; }
    path[n]=0;
    if(!wb_extend(path,4096)) { close_viewer();return -1; }
    if(!viewer) {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED);
        Startup settings={.version=1};
        if(GdiplusStartup(&token,&settings,NULL)) return -1;
        WNDCLASSEXW wc={.cbSize=sizeof(wc),.hInstance=GetModuleHandleW(NULL),.style=CS_DBLCLKS,
            .lpfnWndProc=photo_proc,.lpszClassName=L"WinBloodPhotos",.hCursor=LoadCursorW(NULL,MAKEINTRESOURCEW(32512))};
        wb_class_icons(&wc); RegisterClassExW(&wc);
        viewer=CreateWindowExW(0,wc.lpszClassName,L"WinBlood Photos",WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT,CW_USEDEFAULT,980,700,NULL,NULL,wc.hInstance,NULL);
        if(!viewer) { close_viewer(); return -1; }
        DwmSetWindowAttribute(viewer,20,&wb.dark,sizeof(wb.dark));
        font=CreateFontW(-14,0,0,0,500,0,0,0,1,0,0,5,0,L"Segoe UI");
    }
    WCHAR *name=wcsrchr(path,L'\\');
    swprintf(caption,4608,L"%ls    ·    %llu / %llu    ·    WinBlood Photos",name?name+1:path,position,count);
    SetWindowTextW(viewer,caption);
    load();
    ShowWindow(viewer,SW_SHOW);
    InvalidateRect(viewer,NULL,FALSE);
    action=-1;
    MSG msg;
    while(action<0&&GetMessageW(&msg,NULL,0,0)>0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    if(action<=0) close_viewer();
    return action;
}
