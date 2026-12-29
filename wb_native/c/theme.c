#include "theme.h"
#include <shellapi.h>
#include <math.h>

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

static void ensure_update_timer(void) {
    static BOOL initialized;
    if(initialized) return;
    initialized=TRUE;
    WCHAR marker[MAX_PATH];
    if(wb_neighbor(marker,L"automatic.ini") && GetFileAttributesW(marker)!=INVALID_FILE_ATTRIBUTES)
        SetTimer(NULL,0,30000,update_tick);
}

uint8_t wb_native_light(void) {
    DWORD light = 0, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size);
    return light != 0;
}

static COLORREF color(uint64_t rgb) {
    return RGB((BYTE)(rgb >> 16),(BYTE)(rgb >> 8),(BYTE)rgb);
}

// WCAG relative luminance. Only evaluated on theme/accent changes, never per frame.
static double linear_channel(BYTE v) {
    double x=v/255.0;
    return x<=0.04045 ? x/12.92 : pow((x+0.055)/1.055,2.4);
}
static double luminance(COLORREF c) {
    return .2126*linear_channel(GetRValue(c))+.7152*linear_channel(GetGValue(c))+.0722*linear_channel(GetBValue(c));
}
static double contrast_c(COLORREF a,COLORREF b) {
    double la=luminance(a)+.05, lb=luminance(b)+.05;
    return la>=lb ? la/lb : lb/la;
}
static COLORREF mix_n(COLORREF a,COLORREF b,int num,int den) {
    if(num<0) num=0; if(num>den) num=den;
    return RGB((GetRValue(a)*(den-num)+GetRValue(b)*num)/den,
               (GetGValue(a)*(den-num)+GetGValue(b)*num)/den,
               (GetBValue(a)*(den-num)+GetBValue(b)*num)/den);
}
static COLORREF mix(COLORREF a,COLORREF b,int weight) { return mix_n(a,b,weight,16); }
static COLORREF readable_on(COLORREF c,COLORREF base) {
    COLORREF ink=wb.dark?RGB(255,255,255):RGB(0,0,0);
    for(int i=0;i<16;i++) {
        COLORREF candidate=mix(c,ink,i);
        double a=luminance(candidate)+.05,b=luminance(base)+.05;
        if(wb.dark?a>=4.5*b:b>=4.5*a) return candidate;
    }
    return ink;
}
static COLORREF readable_against(COLORREF c,const COLORREF *bases,int n,int dark) {
    COLORREF ink=dark?RGB(255,255,255):RGB(0,0,0);
    for(int i=0;i<=64;i++) {
        COLORREF candidate=mix_n(c,ink,i,64);
        int ok=1;
        for(int j=0;j<n;j++) if(contrast_c(candidate,bases[j])+1e-9<4.5) { ok=0; break; }
        if(ok) return candidate;
    }
    return ink;
}
static COLORREF readable(COLORREF c) {
    return readable_on(c,wb.dark?wb.selection:wb.border);
}
static COLORREF system_accent_color(void) {
    DWORD value=0, size=sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows\\DWM",L"AccentColor",
        RRF_RT_REG_DWORD,NULL,&value,&size)==ERROR_SUCCESS ? (COLORREF)(value&0xffffff) : RGB(0xDC,0x1F,0x3A);
}

// Legacy 22-field themes (and legacy alternates/custom accents) keep the original
// derivation path. New explicit presets never pass through readable().
static void derive_legacy_palette(void) {
    COLORREF raw=wb.accent;
    if(wb.system_accent) raw=system_accent_color();
    wb.accent=raw;
    wb.selection=mix(wb.panel,raw,wb.dark?1:2);
    wb.selection_hi=mix(wb.selection,raw,1);
    wb.selection_rail=raw;
    wb.accent_hi=mix(raw,RGB(255,255,255),1);
    wb.accent_lo=mix(raw,RGB(0,0,0),wb.dark?4:3);
    wb.accent_pressed=mix(raw,RGB(0,0,0),wb.dark?7:5);
    wb.on_accent=luminance(raw)>.179?RGB(0,0,0):RGB(255,255,255);
    wb.accent_text=readable_on(raw,wb.dark?wb.panel:wb.bg);
    wb.ok=readable(wb.ok);
    wb.warn=readable(wb.warn);
    wb.error=readable(wb.error);
    wb.muted=readable(wb.muted);
    wb.text_disabled=wb.muted;
    wb.border_subtle=wb.border; wb.raised=wb.panel; wb.border_control=wb.border; wb.focus_ring=wb.accent_text;
    wb.surface_top=wb.surface; wb.surface_bottom=wb.surface;
    wb.panel_top=wb.panel; wb.panel_bottom=wb.panel;
    wb.ok_bg=wb.panel; wb.warn_bg=wb.panel; wb.error_bg=wb.panel;
    wb.radius_panel=wb.radius; wb.radius_window=wb.radius;
    wb.role_mode=0;
}

// Contrast-aware custom/Windows accent on top of explicit surface roles.
static void derive_explicit_accent(void) {
    COLORREF raw=wb.accent_mode==2 ? system_accent_color() : wb.accent_raw;
    COLORREF away=wb.dark?RGB(255,255,255):RGB(0,0,0);
    COLORREF fill=away, on=wb.dark?RGB(0,0,0):RGB(255,255,255);
    int found=0;
    for(int i=0;i<=64 && !found;i++) {
        COLORREF cand=mix_n(raw,away,i,64);
        COLORREF wi=contrast_c(RGB(255,255,255),cand)>=contrast_c(RGB(0,0,0),cand)?RGB(255,255,255):RGB(0,0,0);
        COLORREF sel=mix_n(wb.panel,cand,2,16);
        if(contrast_c(wi,cand)>=4.5 && contrast_c(cand,wb.panel)>=3.0 &&
           contrast_c(cand,wb.surface)>=3.0 && contrast_c(cand,wb.bg)>=3.0 &&
           contrast_c(cand,sel)>=3.0) {
            fill=cand; on=wi; found=1;
        }
    }
    COLORREF flip=on==RGB(255,255,255)?RGB(0,0,0):RGB(255,255,255);
    COLORREF hover=fill, pressed=fill;
    for(int i=1;i<=8;i++) {
        hover=mix_n(fill,flip,i,16);
        if(contrast_c(on,hover)>=4.5) break;
    }
    for(int i=1;i<=8;i++) {
        pressed=mix_n(fill,flip,i,8);
        if(contrast_c(on,pressed)>=4.5) break;
    }
    COLORREF selection=mix_n(wb.panel,fill,2,16);
    COLORREF bases[5]={wb.bg,wb.surface,wb.panel,wb.raised,selection};
    COLORREF ink=readable_against(fill,bases,5,wb.dark);
    wb.accent=fill;
    wb.accent_hi=fill;
    wb.accent_lo=hover;
    wb.accent_pressed=pressed;
    wb.on_accent=on;
    wb.accent_text=ink;
    wb.selection=selection;
    wb.selection_hi=mix_n(selection,fill,1,16);
    wb.selection_rail=fill;
    wb.focus_ring=ink;
}

uint8_t wb_native_palette(uint8_t dark,uint64_t bg,uint64_t surface,uint64_t panel,uint64_t border,
 uint64_t text,uint64_t muted,uint64_t accent,uint64_t ok,uint64_t warn,uint64_t error,
 uint64_t radius,uint64_t height,uint8_t centered,uint8_t bottom,uint64_t opacity,uint8_t hide,uint8_t glass) {
    ensure_update_timer();
    wb.role_mode=0; wb.accent_mode=0; wb.accent_raw=0;
    wb.dark=dark;
    wb.bg=color(bg); wb.surface=color(surface); wb.panel=color(panel); wb.border=color(border);
    wb.text=color(text); wb.muted=color(muted); wb.accent=color(accent);
    wb.system_accent=accent==0x1000000;
    wb.ok=color(ok); wb.warn=color(warn); wb.error=color(error);
    wb.radius=radius>16?16:(int)radius; wb.radius_panel=wb.radius; wb.radius_window=wb.radius;
    derive_legacy_palette();
    wb.opacity=opacity>=60&&opacity<=100?(int)opacity:100;
    wb.hide=hide; wb.glass=glass;
    wb.height=height>=36&&height<=64?(int)height:44;
    wb.centered=centered; wb.bottom=bottom;
    return 1;
}

// Explicit round-2 role path. Roles are pre-solved sRGB hex values in the fixed
// 28-role order emitted by wb_core.role_values(); material is [control,panel,window] radii.
uint8_t wb_native_theme_roles(const uint64_t *roles,size_t nroles,const uint64_t *material,size_t nmaterial,
 uint8_t dark,uint64_t height,uint8_t centered,uint8_t bottom,uint64_t opacity,uint8_t hide,uint8_t glass,
 uint8_t accent_mode,uint64_t raw_accent) {
    if(!roles||nroles<28||!material||nmaterial<3) return 0;
    ensure_update_timer();
    wb.role_mode=1;
    wb.dark=dark;
    wb.bg=color(roles[0]); wb.surface=color(roles[1]); wb.panel=color(roles[2]); wb.raised=color(roles[3]);
    wb.surface_top=color(roles[4]); wb.surface_bottom=color(roles[5]);
    wb.panel_top=color(roles[6]); wb.panel_bottom=color(roles[7]);
    wb.border_subtle=color(roles[8]); wb.border=wb.border_subtle; wb.border_control=color(roles[9]);
    wb.text=color(roles[10]); wb.muted=color(roles[11]); wb.text_disabled=color(roles[12]);
    wb.accent=color(roles[13]); wb.accent_hi=wb.accent; wb.accent_lo=color(roles[14]);
    wb.accent_pressed=color(roles[15]); wb.accent_text=color(roles[16]); wb.on_accent=color(roles[17]);
    wb.selection=color(roles[18]); wb.selection_rail=color(roles[19]); wb.focus_ring=color(roles[20]);
    wb.ok=color(roles[22]); wb.ok_bg=color(roles[23]); wb.warn=color(roles[24]); wb.warn_bg=color(roles[25]);
    wb.error=color(roles[26]); wb.error_bg=color(roles[27]);
    wb.accent_mode=accent_mode==2?2:(accent_mode==1?1:0);
    if(raw_accent==0x1000000) wb.accent_mode=2;
    wb.accent_raw=(wb.accent_mode==1)?color(raw_accent):RGB(0,0,0);
    wb.system_accent=wb.accent_mode==2;
    if(wb.accent_mode!=0) derive_explicit_accent();
    wb.selection_hi=mix_n(wb.selection,wb.accent,1,16);
    wb.radius=material[0]>16?16:(int)material[0];
    wb.radius_panel=material[1]>24?24:(int)material[1];
    wb.radius_window=material[2]>24?24:(int)material[2];
    wb.height=height>=36&&height<=64?(int)height:44;
    wb.centered=centered; wb.bottom=bottom;
    wb.opacity=opacity>=60&&opacity<=100?(int)opacity:100;
    wb.hide=hide; wb.glass=glass;
    return 1;
}

static WBPalette cached[3];
static int following;
int wb_refresh_colors(void) {
    if(!following&&!wb.system_accent) return 0;
    WBPalette prior=wb;
    wb=cached[following?(wb_native_light()?1:2):0];
    if(wb.role_mode) {
        if(wb.accent_mode==2) derive_explicit_accent();
        wb.selection_hi=mix_n(wb.selection,wb.accent,1,16);
    } else if(wb.system_accent) derive_legacy_palette();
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
        frame.width=width; frame.height=height;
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
