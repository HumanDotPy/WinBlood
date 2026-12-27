#pragma once
#include <stdint.h>
#include <windows.h>
typedef struct {
    COLORREF bg,surface,panel,border,text,muted,accent,on_accent,selection,ok,warn,error;
    int dark,radius,height,centered,bottom,opacity,hide,glass,system_accent;
} WBPalette;
extern WBPalette wb;
int wb_refresh_colors(void);
static inline void wb_replace_brush(HBRUSH *brush,COLORREF color) {
    HBRUSH next=CreateSolidBrush(color);
    if(!next) return;
    if(*brush) DeleteObject(*brush);
    *brush=next;
}

static inline void wb_settings_notice(void) {
    WCHAR name[128]; DWORD bytes;
    if(GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,name,sizeof(name),&bytes)&&!_wcsicmp(name,L"Default")) return;
    MessageBoxW(NULL,L"Windows Settings may appear on the Windows desktop. Press Ctrl+Alt+Backspace to check there.",L"Windows Settings",MB_ICONINFORMATION);
}
static inline int wb_layout_dpi(int w,int b,int dpi,int minw,int minh) {
    int fit=w*96/minw;
    if(fit>b*96/minh) fit=b*96/minh;
    if(dpi>fit) dpi=fit;
    if(dpi<48) dpi=48;
    return dpi;
}
static inline int wb_fit_dpi(HWND h,int dpi,int minw,int minh,int height) {
    MONITORINFO mi={sizeof(mi)};
    if(!GetMonitorInfoW(MonitorFromWindow(h,MONITOR_DEFAULTTONEAREST),&mi)) return dpi;
    int w=mi.rcWork.right-mi.rcWork.left,b=mi.rcWork.bottom-mi.rcWork.top;
    dpi=wb_layout_dpi(w,b,dpi,minw,minh);
    if(height) {
        int x=MulDiv(1120,dpi,96),y=MulDiv(height,dpi,96);
        if(x>w)x=w;
        if(y>b)y=b;
        SetWindowPos(h,NULL,mi.rcWork.left+(w-x)/2,mi.rcWork.top+(b-y)/2,x,y,SWP_NOACTIVATE|SWP_NOZORDER);
    }
    return dpi;
}

// Wheel messages are fractions or multiples of a detent. Preserve precision
// on touchpads and high-resolution mice without changing the system setting.
static inline int wb_wheel_steps(int *carry,WPARAM keys) {
    int total=*carry+(short)HIWORD(keys);
    *carry=total%WHEEL_DELTA;
    return total/WHEEL_DELTA;
}

// The MSI build embeds each application's icon group as resource 1.
// Shared handles belong to Windows. Unpackaged builds use class defaults.
static inline void wb_class_icons(WNDCLASSEXW *wc) {
    wc->hIcon = LoadIconW(wc->hInstance, MAKEINTRESOURCEW(1));
    if (wc->hIcon)
        wc->hIconSm = (HICON)LoadImageW(wc->hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
}
void wb_personalize(HWND owner);

// Use the Windows symbol font at the host window's scale. Call once per paint.
static inline HFONT wb_symbols(int size) {
    return CreateFontW(-size,0,0,0,FW_NORMAL,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe Fluent Icons");
}
static inline void wb_symbol(HDC dc,HFONT font,RECT box,WCHAR glyph,COLORREF color) {
    HGDIOBJ previous=SelectObject(dc,font);
    COLORREF old=SetTextColor(dc,color);
    DrawTextW(dc,&glyph,1,&box,DT_SINGLELINE|DT_VCENTER|DT_CENTER|DT_NOPREFIX);
    SetTextColor(dc,old);
    SelectObject(dc,previous);
}

// One buffered main window per preview process. Storage expires after the last paint.
HDC wb_begin_frame(HWND hwnd,HDC target,int width,int height);
void wb_finish_frame(HWND hwnd,HDC target,HDC frame,int width,int height);
void wb_drop_frame(HWND hwnd);
