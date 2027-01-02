#include "../../wb_native/c/theme.h"
// WinBlood Setup — Visual Desktop Component Picker, 15-Minute Zero-Install Try Mode,
// and Live Pure-Blood SHA-256 Manifest Verifier Launcher.
// Strictly staged-only: NEVER mutates Windows Shell, Registry defaults, or services!
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _CRT_SECURE_NO_WARNINGS
#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup")
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <commdlg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#define WB_COMP_COUNT 5
#define WB_TARGET_COUNT (WB_COMP_COUNT + 4)
#define TIMER_TRY_EXPIRE 9001
#define TRY_DURATION_SEC (15 * 60)

typedef struct {
    char title[96], binary[64], summary[256];
    int         selected;
    int         present;
    RECT        card_rc;
} SetupCard;

static SetupCard g_cards[WB_COMP_COUNT];
static int card_count;

uint8_t wb_setup_component(const char *title,size_t nt,const char *bin,size_t nb,
                           const char *summary,size_t ns,uint8_t selected) {
    if(card_count>=WB_COMP_COUNT) return 0;
    SetupCard *c=&g_cards[card_count++];
    if(nt>=sizeof(c->title)||nb>=sizeof(c->binary)||ns>=sizeof(c->summary)) return 0;
    memcpy(c->title,title,nt);
    memcpy(c->binary,bin,nb);
    memcpy(c->summary,summary,ns);
    c->selected=selected;
    return 1;
}

static char    g_dist_dir[512] = "";
static char    g_status[320] = "Windows stays in place. Close Setup to end your trial.";
static HFONT   g_sf_h = NULL, g_sf_b = NULL, g_sf_n = NULL, g_sf_s = NULL;
static int setup_focus = -1;
static RECT personalize_rc = {640,16,788,48};
static RECT    g_rc_try, g_rc_stop_try, g_rc_open_dir;
static HANDLE  g_try_procs[8];
static int     g_try_cnt = 0;
static int     g_try_rem_sec = 0;

static void scan_staged_binaries(void) {
    char p[640];
    for (int i = 0; i < WB_COMP_COUNT; ++i) {
        snprintf(p, sizeof(p), "%s\\%s", g_dist_dir, g_cards[i].binary);
        g_cards[i].present = (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
    }
}

static BOOL CALLBACK close_trial_window(HWND hwnd,LPARAM pid) {
    DWORD owner=0;
    GetWindowThreadProcessId(hwnd,&owner);
    if(owner==(DWORD)pid&&IsWindowVisible(hwnd)) PostMessageW(hwnd,WM_CLOSE,0,0);
    return TRUE;
}

static void stop_try_session(HWND hwnd) {
    KillTimer(hwnd, TIMER_TRY_EXPIRE);
    for (int i = 0; i < g_try_cnt; ++i) {
        if (g_try_procs[i]) {
            if(WaitForSingleObject(g_try_procs[i],0)==WAIT_TIMEOUT) {
                EnumWindows(close_trial_window,GetProcessId(g_try_procs[i]));
            }
            CloseHandle(g_try_procs[i]);
            g_try_procs[i] = NULL;
        }
    }
    g_try_cnt = 0;
    g_try_rem_sec = 0;
    snprintf(g_status, sizeof(g_status), "Trial ended.");
    InvalidateRect(hwnd, NULL, FALSE);
}

static void launch_try_child(const char* bin, const char* args) {
    if (g_try_cnt >= 8) return;
    char cmd[768];
    snprintf(cmd, sizeof(cmd), "\"%s\\%s\" %s", g_dist_dir, bin, args ? args : "");
    WCHAR wcmd[768];
    MultiByteToWideChar(CP_UTF8, 0, cmd, -1, wcmd, 767);
    STARTUPINFOW si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        g_try_procs[g_try_cnt++] = pi.hProcess;
    }
}

static void start_try_session(HWND hwnd) {
    stop_try_session(hwnd);
    for (int i=0;i<WB_COMP_COUNT;i++) {
        if (!g_cards[i].selected || !g_cards[i].present) continue;
        launch_try_child(g_cards[i].binary,strcmp(g_cards[i].binary,"zrq-gov-tray.exe")==0 ? "--show --no-tray --instance WinBloodTrial" : "--preview");
    }
    int launched=g_try_cnt;
    if (!launched) {
        strcpy(g_status,"Select an available component to start a trial.");
        InvalidateRect(hwnd,NULL,FALSE);
        return;
    }
    g_try_rem_sec = TRY_DURATION_SEC;
    SetTimer(hwnd, TIMER_TRY_EXPIRE, 1000, NULL);
    snprintf(g_status, sizeof(g_status),
        "Trial started with %d apps. Close Setup or select End trial to stop.", launched);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void draw_round(HDC m, RECT r, int rad, COLORREF f, COLORREF b) {
    HBRUSH br = CreateSolidBrush(f); HPEN pn = CreatePen(PS_SOLID, 1, b);
    HGDIOBJ ob = SelectObject(m, br), op = SelectObject(m, pn);
    if(!wb.radius) rad=0;
    RoundRect(m, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(m, ob); SelectObject(m, op); DeleteObject(br); DeleteObject(pn);
}

static void draw_panel(HDC m, RECT r, int rad, COLORREF top, COLORREF bottom, COLORREF b) {
    if(!wb.radius) rad=0;
    wb_fill_vertical(m,&r,rad,top,bottom);
    HPEN pn=CreatePen(PS_SOLID,1,b);
    HGDIOBJ op=SelectObject(m,pn),ob=SelectObject(m,GetStockObject(NULL_BRUSH));
    RoundRect(m,r.left,r.top,r.right,r.bottom,rad,rad);
    SelectObject(m,op);SelectObject(m,ob);DeleteObject(pn);
}

static void draw_txt(HDC m, HFONT f, COLORREF col, RECT r, const char* s, UINT fl) {
    WCHAR w[768]={0}; MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 767); w[511] = L'\0';
    SelectObject(m, f); SetTextColor(m, col);
    DrawTextW(m, w, -1, &r, fl | DT_NOPREFIX);
}

static RECT setup_target(int i) {
    RECT buttons[]={g_rc_try,g_rc_stop_try,g_rc_open_dir,personalize_rc};
    return i<WB_COMP_COUNT ? g_cards[i].card_rc : buttons[i-WB_COMP_COUNT];
}

static void paint_setup(HWND hwnd) {
    PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    HDC mem=wb_begin_frame(hwnd,hdc,W,H);
    if(!mem) { EndPaint(hwnd,&ps); return; }
    HBRUSH bg = CreateSolidBrush(wb.bg); FillRect(mem, &rc, bg); DeleteObject(bg);
    SetBkMode(mem, TRANSPARENT);

    // Header
    RECT hdr = { 24, 16, W - 24, 48 };
    draw_txt(mem, g_sf_h, wb.text, hdr, "Choose apps to try", DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    draw_panel(mem,personalize_rc,wb.radius,wb.panel_top,wb.panel_bottom,wb.border_control);
    draw_txt(mem,g_sf_b,wb.text,personalize_rc,"Personalization",DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    RECT sub = { 24, 48, W - 24, 70 };
    char sub_s[600];
    snprintf(sub_s,sizeof(sub_s),"Try WinBlood for 15 minutes without installing anything.");
    draw_txt(mem, g_sf_s, wb.muted, sub, sub_s, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    HFONT icons=wb_symbols(22);
    const WCHAR symbols[]={0xe721,0xe9d9,0xe838,0xeda2,0xe71d,0xe91b};
    for(int i=0;i<card_count;i++) {
        SetupCard *c=&g_cards[i];
        int y=86+i*72;
        RECT card={24,y,W-24,y+66};
        c->card_rc=card;
        draw_panel(mem,card,wb.radius_panel,wb.surface_top,wb.surface_bottom,wb.border_subtle);
        wb_symbol(mem,icons,(RECT){36,y,82,y+66},symbols[i],c->selected?wb.accent_text:wb.muted);
        draw_txt(mem,g_sf_b,wb.text,(RECT){94,y+9,W-110,y+32},c->title,DT_LEFT|DT_SINGLELINE|DT_VCENTER);
        draw_txt(mem,g_sf_n,wb.muted,(RECT){94,y+32,W-110,y+56},c->summary,DT_LEFT|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
        RECT box={W-72,y+22,W-50,y+44};
        if(c->present) {
            if(c->selected) wb_gloss_box(mem,&box,6,wb.accent_hi,wb.accent_lo,wb.accent);
            else draw_round(mem,box,6,wb.panel,wb.border_control);
            if(c->selected) wb_symbol(mem,g_sf_b,box,0x2713,wb.on_accent);
        } else draw_txt(mem,g_sf_s,wb.warn,(RECT){W-106,y,W-34,y+66},"Missing",DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    }
    DeleteObject(icons);

    // Action Bar
    int by = H - 84;
    g_rc_try      = (RECT){ 24,  by, 260, by + 36 };
    g_rc_stop_try = (RECT){ 270, by, 404, by + 36 };
    g_rc_open_dir = (RECT){ 414, by, 610, by + 36 };

    wb_gloss_box(mem, &g_rc_try, 7, wb.accent_hi, wb.accent_lo, wb.accent);
    draw_round(mem, g_rc_stop_try, 7, wb.panel, g_try_cnt > 0 ? wb.error : wb.border_control);
    draw_round(mem, g_rc_open_dir, 7, wb.panel, wb.border_control);

    char try_lbl[64];
    if (g_try_cnt > 0) snprintf(try_lbl, sizeof(try_lbl), "Try Active (%02d:%02d left)", g_try_rem_sec / 60, g_try_rem_sec % 60);
    else snprintf(try_lbl, sizeof(try_lbl), "Try for 15 minutes");
    draw_txt(mem, g_sf_b, wb.on_accent, g_rc_try, try_lbl, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    draw_txt(mem, g_sf_b, g_try_cnt > 0 ? wb.text : wb.muted, g_rc_stop_try, "End trial", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    draw_txt(mem, g_sf_n, wb.text, g_rc_open_dir, "Open folder", DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Footer Status
    RECT st_rc = { 24, H - 36, W - 24, H - 10 };
    draw_txt(mem, g_sf_s, wb.muted, st_rc, g_status, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    if(setup_focus>=0) {
        RECT focus=setup_target(setup_focus);
        InflateRect(&focus,-3,-3);
        DrawFocusRect(mem,&focus);
    }
    wb_finish_frame(hwnd,hdc,mem,W,H);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK setup_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_KEYDOWN:
            if(wp==VK_TAB) {
                setup_focus=(setup_focus+(GetKeyState(VK_SHIFT)<0?WB_TARGET_COUNT-1:1))%WB_TARGET_COUNT;
                InvalidateRect(hwnd,NULL,FALSE);
            } else if((wp==VK_RETURN||wp==VK_SPACE)&&setup_focus>=0) {
                RECT r=setup_target(setup_focus);
                SendMessageW(hwnd,WM_LBUTTONDOWN,0,MAKELPARAM(r.left+6,r.top+6));
            }
            return 0;
        case WM_TIMER:
            if (wp == TIMER_TRY_EXPIRE) {
                if (g_try_rem_sec > 0) g_try_rem_sec--;
                if (g_try_rem_sec <= 0) stop_try_session(hwnd);
                else InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if(PtInRect(&personalize_rc,pt)) { wb_personalize(hwnd); return 0; }
            for(int i=0;i<WB_TARGET_COUNT;i++) {
                RECT r=setup_target(i);
                if(PtInRect(&r,pt)) setup_focus=i;
            }
            for (int i = 0; i < WB_COMP_COUNT; ++i) {
                if (PtInRect(&g_cards[i].card_rc, pt)) {
                    if(!g_cards[i].present) return 0;
                    g_cards[i].selected = !g_cards[i].selected;
                    // Selecting Bar automatically enables Search & Files (mirrors pure Blood resolve_install_order!)
                    if((i==0||i==2)&&!g_cards[i].selected) g_cards[4].selected=0;
                    if (i == 4 && g_cards[4].selected) { g_cards[0].selected = 1; g_cards[2].selected = 1; }
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }
            if (PtInRect(&g_rc_try, pt)) { if(!g_try_cnt) start_try_session(hwnd); return 0; }
            if (PtInRect(&g_rc_stop_try, pt) && g_try_cnt > 0) { stop_try_session(hwnd); return 0; }
            if (PtInRect(&g_rc_open_dir, pt)) {
                WCHAR wd[512]; MultiByteToWideChar(CP_UTF8, 0, g_dist_dir, -1, wd, 511);
                ShellExecuteW(NULL, L"open", wd, NULL, NULL, SW_SHOWNORMAL);
                return 0;
            }
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_SETTINGCHANGE: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case 0x0320:
            if(wb_refresh_colors()) {

                RedrawWindow(hwnd,NULL,NULL,RDW_INVALIDATE|RDW_ALLCHILDREN);
            }
            break;
        case WM_PAINT: paint_setup(hwnd); return 0;
        case WM_DESTROY: wb_drop_frame(hwnd);
            if (g_try_cnt > 0) stop_try_session(hwnd);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int32_t wb_setup_ui_run(const char* dist_dir, size_t dlen, uint8_t preview_mode) {
    (void)preview_mode;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED);
    if (dist_dir && dlen > 0) {
        size_t n = dlen < sizeof(g_dist_dir) - 1 ? dlen : sizeof(g_dist_dir) - 1;
        memcpy(g_dist_dir, dist_dir, n); g_dist_dir[n] = '\0';
    }
    else {
        WCHAR path[512]={0};
        if(GetModuleFileNameW(NULL,path,512)>=512 || !wcsrchr(path,L'\\')) return -1;
        *wcsrchr(path,L'\\')=0;
        if(!WideCharToMultiByte(CP_UTF8,0,path,-1,g_dist_dir,sizeof(g_dist_dir),NULL,NULL)) return -1;
    }
    scan_staged_binaries();

    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc; memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = setup_wnd_proc; wc.hInstance = hi;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)); wc.lpszClassName = L"WinBloodSetupClass";
    wb_class_icons(&wc);
    RegisterClassExW(&wc);

    HWND hw = CreateWindowExW(0, L"WinBloodSetupClass", L"WinBlood Setup — Staged Preview",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT, 840, 665, NULL, NULL, hi, NULL);
    if (!hw) return -1;

    BOOL dark = wb.dark;
    DwmSetWindowAttribute(hw, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    g_sf_h = CreateFontW(-24, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_sf_b = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_sf_n = CreateFontW(-14, 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_sf_s = CreateFontW(-13, 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    DeleteObject(g_sf_h); DeleteObject(g_sf_b); DeleteObject(g_sf_n); DeleteObject(g_sf_s);
    return 0;
}

// Each command returns to Blood to update the same tokens used by all consumers.
static HWND editor;
static uint64_t command;
static int selected_family, selected_legacy, selected_mode, custom_accent, save_error;
static COLORREF swatches[10];
static COLORREF custom_colors[16];

static void editor_label(HDC dc,int y,const char *s,HFONT font,COLORREF ink) {
    draw_txt(dc,font,ink,(RECT){24,y,664,y+30},s,DT_SINGLELINE|DT_VCENTER);
}

static void editor_panel(HDC dc,RECT r,int rad,COLORREF top,COLORREF bottom,COLORREF border) {
    wb_fill_vertical(dc,&r,rad,top,bottom);
    HPEN pen=CreatePen(PS_SOLID,1,border);
    HGDIOBJ op=SelectObject(dc,pen),ob=SelectObject(dc,GetStockObject(NULL_BRUSH));
    RoundRect(dc,r.left,r.top,r.right,r.bottom,rad,rad);
    SelectObject(dc,ob);SelectObject(dc,op);DeleteObject(pen);
}

static int editor_active(int id) {
    if(id>=10 && id<15) return id-10==selected_family;
    if(id>=30 && id<33) return id-30==selected_mode;
    if(id>=40 && id<45) return id-40==selected_legacy;
    if(id==17) return !custom_accent && !wb.system_accent;
    if(id==16) return wb.system_accent;
    if(id==25) return custom_accent;
    if(id==18) return wb.radius>0;
    if(id==23) return wb.hide;
    if(id==24) return wb.glass;
    return 0;
}

static LRESULT CALLBACK editor_proc(HWND h,UINT msg,WPARAM w,LPARAM l) {
    switch(msg) {
    case WM_CLOSE: command=2; return 0;
    case WM_COMMAND: {
        int id=LOWORD(w);
        if(id==26) {
            ShellExecuteW(h,L"open",L"ms-settings:colors",NULL,NULL,SW_SHOWNORMAL);
        } else if(id==25) {
            CHOOSECOLORW cc={sizeof(cc)};
            cc.hwndOwner=h; cc.rgbResult=wb.accent; cc.lpCustColors=custom_colors;
            cc.Flags=CC_FULLOPEN|CC_RGBINIT;
            if(ChooseColorW(&cc)) command=0x2000000+RGB(GetBValue(cc.rgbResult),GetGValue(cc.rgbResult),GetRValue(cc.rgbResult));
        } else command=id;
        return 0;
    }
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *d=(DRAWITEMSTRUCT*)l;
        int id=d->CtlID;
        int active=editor_active(id);
        WCHAR label[64]={0};
        GetWindowTextW(d->hwndItem,label,64);
        RECT r=d->rcItem;
        HDC dc=d->hDC;
        SetDCBrushColor(dc,wb.bg); FillRect(dc,&r,GetStockObject(DC_BRUSH));
        int preset=(id>=10 && id<15) || (id>=40 && id<45);
        int primary=id==1;
        COLORREF fill=active?wb.selection:wb.panel;
        COLORREF edge=(d->itemState&ODS_FOCUS)?wb.focus_ring:active?wb.accent:wb.border_control;
        if(primary) wb_gloss_box(dc,&r,wb.radius,wb.accent_hi,wb.accent_lo,wb.accent);
        else draw_round(dc,r,wb.radius,fill,edge);
        if(preset) {
            int idx=id<15?id-10:(id-40)+5;
            draw_round(dc,(RECT){8,12,20,24},12,swatches[idx],wb.muted);
            r.left+=17;
        }
        SelectObject(dc,g_sf_n);
        SetBkMode(dc,TRANSPARENT);
        SetTextColor(dc,primary?wb.on_accent:(active&&!preset?wb.accent_text:wb.text));
        DrawTextW(dc,label,-1,&r,DT_SINGLELINE|DT_CENTER|DT_VCENTER);
        if((d->itemState&ODS_FOCUS)&&!preset) { InflateRect(&r,-4,-4); DrawFocusRect(dc,&r); }
        return TRUE;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc=BeginPaint(h,&ps);
        SetBkMode(dc,TRANSPARENT);
        SetDCBrushColor(dc,wb.bg); FillRect(dc,&ps.rcPaint,GetStockObject(DC_BRUSH));
        editor_label(dc,12,"Personalization",g_sf_h,wb.text);
        draw_round(dc,(RECT){8,16,12,36},4,wb.accent,wb.accent);
        editor_panel(dc,(RECT){24,48,656,136},wb.radius_panel,wb.surface_top,wb.surface_bottom,wb.border);
        draw_txt(dc,g_sf_b,wb.text,(RECT){44,56,614,82},"WinBlood   /   Files",DT_VCENTER|DT_SINGLELINE);
        draw_txt(dc,g_sf_n,wb.muted,(RECT){44,84,470,122},"Home    /    Documents    /    Projects",DT_VCENTER|DT_SINGLELINE);
        RECT new_folder={480,86,634,122};
        wb_gloss_box(dc,&new_folder,wb.radius,wb.accent_hi,wb.accent_lo,wb.accent);
        draw_txt(dc,g_sf_b,wb.on_accent,(RECT){480,86,634,122},"New folder",DT_VCENTER|DT_CENTER|DT_SINGLELINE);
        editor_label(dc,144,"Family",g_sf_b,wb.text);
        editor_label(dc,210,"Appearance mode",g_sf_b,wb.text);
        editor_label(dc,276,"Accent and corners",g_sf_b,wb.text);
        editor_label(dc,342,"Classic looks",g_sf_b,wb.text);
        editor_label(dc,408,"Optional desktop bar",g_sf_b,wb.text);
        editor_label(dc,516,save_error?"Could not save theme.json. Check folder permissions and retry.":"Reopen apps to apply changes. Bar settings only apply when you launch Bar.",g_sf_n,save_error?wb.error:wb.muted);
        EndPaint(h,&ps); return 0;
    }
    }
    return DefWindowProcW(h,msg,w,l);
}

static void editor_button(int id,int x,int y,int width,const WCHAR *label) {
    HWND b=GetDlgItem(editor,id);
    int h=(id==1||id==2)?36:34;
    if(!b) {
        b=CreateWindowExW(0,L"BUTTON",label,WS_VISIBLE|WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,
            x,y,width,h,editor,(HMENU)(INT_PTR)id,GetModuleHandleW(NULL),NULL);
        SendMessageW(b,WM_SETFONT,(WPARAM)g_sf_n,FALSE);
    } else SetWindowTextW(b,label);
}

uint64_t wb_setup_edit(uint8_t family_idx,uint8_t legacy_idx,uint8_t mode,const uint8_t *colors,size_t len,uint8_t custom,uint8_t failed) {
    if(len!=3*ARRAYSIZE(swatches)) return 0;
    if(!editor) {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED);
        WNDCLASSW wc={0};
        wc.lpfnWndProc=editor_proc; wc.hInstance=GetModuleHandleW(NULL);
        wc.lpszClassName=L"WinBloodAppearance"; wc.hCursor=LoadCursorW(NULL,MAKEINTRESOURCEW(32512));
        wc.hIcon=LoadIconW(wc.hInstance,MAKEINTRESOURCEW(1));
        RegisterClassW(&wc);
        g_sf_h=CreateFontW(-24,0,0,0,600,0,0,0,1,0,0,5,0,L"Segoe UI");
        g_sf_b=CreateFontW(-16,0,0,0,600,0,0,0,1,0,0,5,0,L"Segoe UI");
        g_sf_n=CreateFontW(-14,0,0,0,400,0,0,0,1,0,0,5,0,L"Segoe UI");
        // Compact 696x646 fits cleanly inside a 300%-DPI 4K TV work area (672 logical px).
        int w=696,h=646,x=CW_USEDEFAULT,y=CW_USEDEFAULT;
        POINT pt={0}; GetCursorPos(&pt);
        MONITORINFO mi={sizeof(mi)};
        if(GetMonitorInfoW(MonitorFromPoint(pt,MONITOR_DEFAULTTONEAREST),&mi)) {
            int mw=mi.rcWork.right-mi.rcWork.left,mh=mi.rcWork.bottom-mi.rcWork.top;
            x=mi.rcWork.left+(mw-w)/2;
            y=mi.rcWork.top+(mh-h)/2;
            if(x<mi.rcWork.left) x=mi.rcWork.left;
            if(y<mi.rcWork.top) y=mi.rcWork.top;
        }
        editor=CreateWindowExW(WS_EX_CONTROLPARENT,wc.lpszClassName,L"WinBlood Personalization",
            WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX|WS_CLIPCHILDREN,x,y,w,h,NULL,NULL,wc.hInstance,NULL);
        if(!editor) return 0;
    }
    command=0; selected_family=family_idx; selected_legacy=legacy_idx; selected_mode=mode; custom_accent=custom; save_error=failed;
    DwmSetWindowAttribute(editor,DWMWA_USE_IMMERSIVE_DARK_MODE,&wb.dark,sizeof(BOOL));
    for(int i=0;i<10;i++) swatches[i]=RGB(colors[3*i],colors[3*i+1],colors[3*i+2]);
    static const WCHAR *families[]={L"Blood",L"Amethyst",L"Gamma",L"Emerald",L"Amber"};
    static const WCHAR *modes[]={L"Follow Windows",L"Dark",L"Light"};
    static const WCHAR *legacy[]={L"Mint",L"Light",L"Terminal",L"Ruby",L"Classic"};
    for(int i=0;i<5;i++) editor_button(10+i,24+i*127,170,122,families[i]);
    for(int i=0;i<3;i++) editor_button(30+i,24+i*215,236,202,modes[i]);
    editor_button(17,24,302,152,L"Preset accent");
    editor_button(16,184,302,152,L"Windows accent");
    editor_button(25,344,302,152,L"Custom color…");
    editor_button(18,504,302,152,wb.radius?L"Rounded":L"Square");
    for(int i=0;i<5;i++) editor_button(40+i,24+i*127,368,122,legacy[i]);
    editor_button(19,24,434,152,wb.bottom?L"Bottom":L"Top");
    editor_button(20,184,434,152,wb.centered?L"Centered":L"Left aligned");
    WCHAR label[64];
    swprintf(label,64,L"Height  %d px",wb.height); editor_button(21,344,434,152,label);
    swprintf(label,64,L"Opacity  %d%%",wb.opacity); editor_button(22,504,434,152,label);
    editor_button(23,24,474,152,wb.hide?L"Auto-hide on":L"Auto-hide off");
    editor_button(24,184,474,152,wb.glass?L"Glass on":L"Glass off");
    editor_button(26,344,474,312,L"Windows color settings");
    editor_button(27,24,552,180,L"Installed Apps");
    editor_button(2,344,552,152,L"Cancel");
    editor_button(1,504,552,152,L"Save");
    if(!IsWindowVisible(editor)) {
        ShowWindow(editor,SW_SHOW);
        if(family_idx<5) SetFocus(GetDlgItem(editor,10+family_idx));
        else if(legacy_idx<5) SetFocus(GetDlgItem(editor,40+legacy_idx));
        else SetFocus(GetDlgItem(editor,1));
    }
    RedrawWindow(editor,NULL,NULL,RDW_INVALIDATE|RDW_ALLCHILDREN|RDW_UPDATENOW);
    MSG msg;
    while(!command&&GetMessageW(&msg,NULL,0,0)>0) {
        if(msg.message==WM_KEYDOWN&&msg.wParam==VK_RETURN) SendMessageW(editor,WM_COMMAND,GetDlgCtrlID(GetFocus()),0);
        else if(!IsDialogMessageW(editor,&msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    if(command==27 && editor) { DestroyWindow(editor); editor=NULL; }
    return command==2?0:command;
}
