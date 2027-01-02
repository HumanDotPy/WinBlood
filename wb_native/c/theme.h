#pragma once
#include <stdint.h>
#include <windows.h>
typedef struct {
    // Core/base roles. `border` aliases border_subtle for legacy painters.
    COLORREF bg,surface,panel,raised,border_subtle,border,border_control,text,muted,text_disabled;
    // Accent roles: raw fill for primary controls, contrast-safe ink for text/icons,
    // restrained gloss endpoints and explicit pressed overlay.
    COLORREF accent,accent_text,accent_hi,accent_lo,accent_pressed,on_accent;
    COLORREF selection,selection_hi,selection_rail,focus_ring;
    // Material endpoints and status pairs from explicit R&D roles (legacy derives).
    COLORREF surface_top,surface_bottom,panel_top,panel_bottom;
    COLORREF ok,warn,error,ok_bg,warn_bg,error_bg;
    int dark,radius,radius_panel,radius_window,height,centered,bottom,opacity,hide,glass,system_accent;
    int role_mode;              // 1 = explicit round-2 role palette, 0 = legacy derived palette
    int accent_mode;            // explicit path: 0 preset roles, 1 custom raw accent, 2 Windows accent
    COLORREF accent_raw;        // raw custom accent (accent_mode == 1)
} WBPalette;
extern WBPalette wb;
int wb_refresh_colors(void);
static inline void wb_replace_brush(HBRUSH *brush,COLORREF color) {
    HBRUSH next=CreateSolidBrush(color);
    if(!next) return;
    if(*brush) DeleteObject(*brush);
    *brush=next;
}

static inline COLORREF wb_mix_color(COLORREF a,COLORREF b,int weight) {
    if(weight<0) weight=0;
    if(weight>16) weight=16;
    return RGB((GetRValue(a)*(16-weight)+GetRValue(b)*weight)/16,
               (GetGValue(a)*(16-weight)+GetGValue(b)*weight)/16,
               (GetBValue(a)*(16-weight)+GetBValue(b)*weight)/16);
}

// Subtle two-endpoint fill used by the shared shell material. Keeps all GDI
// painting in one clipped pass and never allocates per-pixel resources.
static inline void wb_fill_vertical(HDC dc,const RECT *rc,int radius,COLORREF top,COLORREF bottom) {
    if(!dc||!rc||rc->right<=rc->left||rc->bottom<=rc->top) return;
    int h=rc->bottom-rc->top;
    int bands=h<36?h:36;
    if(bands<1) bands=1;
    int saved=SaveDC(dc);
    if(radius>0) {
        HRGN clip=CreateRoundRectRgn(rc->left,rc->top,rc->right+1,rc->bottom+1,radius,radius);
        if(clip){ExtSelectClipRgn(dc,clip,RGN_AND);DeleteObject(clip);}
    } else {
        IntersectClipRect(dc,rc->left,rc->top,rc->right,rc->bottom);
    }
    for(int i=0;i<bands;i++){
        int y0=rc->top+MulDiv(h,i,bands);
        int y1=rc->top+MulDiv(h,i+1,bands);
        RECT band={rc->left,y0,rc->right,y1<rc->bottom?y1+1:rc->bottom};
        COLORREF col=wb_mix_color(top,bottom,bands>1?(i*16)/(bands-1):0);
        HBRUSH br=CreateSolidBrush(col);
        if(br){FillRect(dc,&band,br);DeleteObject(br);}
    }
    if(saved) RestoreDC(dc,saved);
}

// Restrained top-to-bottom material for primary controls and active states.
static inline void wb_gloss_box(HDC dc,const RECT *rc,int radius,COLORREF top,COLORREF bottom,COLORREF border) {
    if(!dc||!rc||rc->right<=rc->left||rc->bottom<=rc->top) return;
    wb_fill_vertical(dc,rc,radius,top,bottom);
    HPEN pen=CreatePen(PS_SOLID,1,border);
    HGDIOBJ op=SelectObject(dc,pen),ob=SelectObject(dc,GetStockObject(NULL_BRUSH));
    RoundRect(dc,rc->left,rc->top,rc->right,rc->bottom,radius,radius);
    SelectObject(dc,ob);SelectObject(dc,op);DeleteObject(pen);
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
// WM_DPICHANGED arrives before the window has moved. Fit to the destination.
static inline int wb_move_dpi(const RECT *target,int dpi,int minw,int minh) {
    MONITORINFO mi={sizeof(mi)};
    if(!GetMonitorInfoW(MonitorFromRect(target,MONITOR_DEFAULTTONEAREST),&mi)) return dpi;
    return wb_layout_dpi(mi.rcWork.right-mi.rcWork.left,mi.rcWork.bottom-mi.rcWork.top,dpi,minw,minh);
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
