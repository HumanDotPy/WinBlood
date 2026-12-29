#include "theme.h"
#include <shellapi.h>

#include "update.h"
WBPalette wb;

// No networking in the UI process. Only installed builds with the optional
// automatic feature get a timer. Short-lived windows incur no worker startup.
static void CALLBACK update_tick(HWND window,UINT msg,UINT_PTR timer,DWORD now) {
    KillTimer(NULL,timer);
    WCHAR config[MAX_PATH],exe[MAX_PATH];
    if(!wb_neighbor(config,L"automatic.ini") || GetFileAttributesW(config)==INVALID_FILE_ATTRIBUTES) return;
    SetTimer(NULL,0,3600000,update_tick);
    if(!wb_neighbor(config,L"updates.ini") || !wb_neighbor(exe,L"wb-setup.exe")) return;
    if(!wb_due(GetPrivateProfileIntW(L"Updates",L"Nightly",0,config))) return;
    STARTUPINFOW si={.cb=sizeof(si)};
    PROCESS_INFORMATION pi={0};
    WCHAR cmd[]=L"wb-setup.exe --scheduled";
    if(CreateProcessW(exe,cmd,NULL,NULL,FALSE,CREATE_NO_WINDOW,NULL,NULL,&si,&pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}


uint8_t wb_native_light(void) {
    DWORD light = 0, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size);
    return light != 0;
}

static COLORREF color(uint64_t rgb) {
    return RGB(rgb >> 16, rgb >> 8, rgb);
}

// WCAG relative luminance. Only evaluated when the palette changes.
#include <math.h>
static double linear_channel(BYTE v) {
    double x=v/255.0;
    return x<=0.04045 ? x/12.92 : pow((x+0.055)/1.055,2.4);
}
static double luminance(COLORREF c) {
    return .2126*linear_channel(GetRValue(c))+.7152*linear_channel(GetGValue(c))+.0722*linear_channel(GetBValue(c));
}
static COLORREF mix(COLORREF a,COLORREF b,int weight) {
    return RGB((GetRValue(a)*(16-weight)+GetRValue(b)*weight)/16,
               (GetGValue(a)*(16-weight)+GetGValue(b)*weight)/16,
               (GetBValue(a)*(16-weight)+GetBValue(b)*weight)/16);
}
static COLORREF readable_on(COLORREF c,COLORREF base) {
    COLORREF ink=wb.dark?RGB(255,255,255):RGB(0,0,0);
    for(int i=0;i<16;i++) {
        COLORREF candidate=mix(c,ink,i);
        double a=luminance(candidate)+.05,b=luminance(base)+.05;
        if(wb.dark?a>=4.5*b:b>=4.5*a) return candidate;
    }
    return ink;
}
static COLORREF readable(COLORREF c) {
    return readable_on(c,wb.dark?wb.selection:wb.border);
}

// Derive every interaction state from the selected accent once. The raw
// accent stays saturated for fills/borders; accent_text is the contrast-safe
// ink, and hi/lo are restrained gloss endpoints for primary controls.
static COLORREF accent_fallback(void) { return RGB(0xDC,0x1F,0x3A); }
static void derive_palette(void) {
    COLORREF raw=wb.accent;
    if(wb.system_accent) {
        DWORD value=0, size=sizeof(value);
        raw=RegGetValueW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows\\DWM",L"AccentColor",
            RRF_RT_REG_DWORD,NULL,&value,&size)==ERROR_SUCCESS ? value&0xffffff : accent_fallback();
    }
    wb.accent=raw;
    wb.selection=mix(wb.panel,raw,wb.dark?1:2);
    wb.selection_hi=mix(wb.selection,raw,1);
    wb.accent_hi=mix(raw,RGB(255,255,255),1);
    wb.accent_lo=mix(raw,RGB(0,0,0),wb.dark?4:3);
    wb.on_accent=luminance(raw)>.179?RGB(0,0,0):RGB(255,255,255);
    wb.accent_text=readable_on(raw,wb.dark?wb.panel:wb.bg);
    wb.ok=readable(wb.ok);
    wb.warn=readable(wb.warn);
    wb.error=readable(wb.error);
    wb.muted=readable(wb.muted);
}

uint8_t wb_native_palette(uint8_t dark,uint64_t bg,uint64_t surface,uint64_t panel,uint64_t border,
 uint64_t text,uint64_t muted,uint64_t accent,uint64_t ok,uint64_t warn,uint64_t error,
 uint64_t radius,uint64_t height,uint8_t centered,uint8_t bottom,uint64_t opacity,uint8_t hide,uint8_t glass) {
    static BOOL initialized;
    if(!initialized) {
        initialized=TRUE;
        WCHAR marker[MAX_PATH];
        if(wb_neighbor(marker,L"automatic.ini") && GetFileAttributesW(marker)!=INVALID_FILE_ATTRIBUTES)
            SetTimer(NULL,0,30000,update_tick);
    }
    wb.dark=dark;
    wb.bg=color(bg);
    wb.surface=color(surface);
    wb.panel=color(panel);
    wb.border=color(border);
    wb.text=color(text);
    wb.muted=color(muted);
    wb.accent=color(accent);
    wb.system_accent=accent==0x1000000;
    wb.ok=color(ok); wb.warn=color(warn); wb.error=color(error); wb.muted=color(muted);
    derive_palette();
    wb.opacity=opacity>=60&&opacity<=100?(int)opacity:100;
    wb.hide=hide;
    wb.glass=glass;
    wb.radius=radius>16?16:(int)radius;
    wb.height=height>=36&&height<=64?(int)height:44;
    wb.centered=centered;
    wb.bottom=bottom;
    return 1;
}

static WBPalette cached[3];
static int following;
int wb_refresh_colors(void) {
    if(!following&&!wb.system_accent) return 0;
    WBPalette prior=wb;
    wb=cached[following?(wb_native_light()?1:2):0];
    if(wb.system_accent) derive_palette();
    return memcmp(&prior,&wb,sizeof(wb))!=0;
}
uint8_t wb_native_cache(uint8_t slot) {
    if(slot>2) return 0;
    cached[slot]=wb;
    following=slot!=0;
    if(slot!=1) wb_refresh_colors();
    return 1;
}

void wb_personalize(HWND owner) {
    WCHAR file[MAX_PATH]={0};
    if(GetModuleFileNameW(NULL,file,MAX_PATH)>=MAX_PATH) return;
    WCHAR *name=wcsrchr(file,L'\\');
    if(!name || wcscpy_s(name+1,MAX_PATH-(name+1-file),L"wb-setup.exe")) return;
    if((INT_PTR)ShellExecuteW(owner,L"open",file,L"--personalize",NULL,SW_SHOWNORMAL)<=32)
        MessageBoxW(owner,L"Keep wb-setup.exe beside this preview.",L"WinBlood Personalization",MB_OK|MB_ICONWARNING);
}

static struct {
    HDC dc;
    HBITMAP bitmap;
    int width,height;
    BOOL busy;
} frame;

#define FRAME_EXPIRY 0x7742

void wb_drop_frame(HWND hwnd) {
    if(frame.busy) return;
    KillTimer(hwnd,FRAME_EXPIRY);
    if(frame.dc) DeleteDC(frame.dc);
    if(frame.bitmap) DeleteObject(frame.bitmap);
    ZeroMemory(&frame,sizeof(frame));
}

static void CALLBACK expire_frame(HWND hwnd,UINT msg,UINT_PTR id,DWORD now) {
    (void)msg; (void)id; (void)now;
    wb_drop_frame(hwnd);
}

HDC wb_begin_frame(HWND hwnd,HDC target,int width,int height) {
    if(frame.busy || width<=0 || height<=0) return NULL;
    if(width!=frame.width || height!=frame.height) {
        wb_drop_frame(hwnd);
        frame.dc=CreateCompatibleDC(target);
        frame.bitmap=CreateCompatibleBitmap(target,width,height);
        if(!frame.dc || !frame.bitmap || !SelectObject(frame.dc,frame.bitmap)) {
            wb_drop_frame(hwnd);
            return NULL;
        }
        frame.width=width;
        frame.height=height;
    }
    if(!SaveDC(frame.dc)) return NULL;
    frame.busy=TRUE;
    return frame.dc;
}

void wb_finish_frame(HWND hwnd,HDC target,HDC dc,int width,int height) {
    BitBlt(target,0,0,width,height,dc,0,0,SRCCOPY);
    RestoreDC(dc,-1);
    frame.busy=FALSE;
    if(!SetTimer(hwnd,FRAME_EXPIRY,350,expire_frame)) wb_drop_frame(hwnd);
}
