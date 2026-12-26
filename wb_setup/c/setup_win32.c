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
#define WB_TARGET_COUNT (WB_COMP_COUNT + 5)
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
static RECT    g_rc_try, g_rc_verify, g_rc_stop_try, g_rc_open_dir;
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

static void verify_manifest_now(HWND hwnd) {
    // Invoke ourselves in CLI mode (`wb-setup.exe verify <dist_dir>`) via hidden pipe so Pure Blood SHA-256 checks every binary!
    WCHAR self[MAX_PATH] = L"", wcmd[820] = L"", wdir[512] = L"";
    if (GetModuleFileNameW(NULL, self, MAX_PATH - 1) == 0) return;
    MultiByteToWideChar(CP_UTF8, 0, g_dist_dir, -1, wdir, 511);
    _snwprintf(wcmd, 819, L"\"%ls\" verify \"%ls\"", self, wdir);

    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE hr = NULL, hw = NULL;
    if (!CreatePipe(&hr, &hw, &sa, 0)) return;
    SetHandleInformation(hr, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hw; si.hStdError = hw;
    memset(&pi, 0, sizeof(pi));
    char buf[512] = "";
    DWORD rc = 1;
    if (CreateProcessW(NULL, wcmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(hw); hw = NULL;
        DWORD n = 0;
        ReadFile(hr, buf, sizeof(buf) - 1, &n, NULL);
        buf[n] = '\0';
        WaitForSingleObject(pi.hProcess, 8000);
        GetExitCodeProcess(pi.hProcess, &rc);
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    }
    if (hw) CloseHandle(hw);
    CloseHandle(hr);

    for (char* c = buf; *c; ++c) { if (*c == '\r' || *c == '\n') *c = ' '; }
    if (rc == 0) snprintf(g_status, sizeof(g_status), "All files passed SHA-256 verification.");
    else snprintf(g_status, sizeof(g_status), "SHA-256 Manifest Check FAILED: %.260s", buf[0] ? buf : "manifest.txt missing or mismatch");
    InvalidateRect(hwnd, NULL, FALSE);
}

static void draw_round(HDC m, RECT r, int rad, COLORREF f, COLORREF b) {
    HBRUSH br = CreateSolidBrush(f); HPEN pn = CreatePen(PS_SOLID, 1, b);
    HGDIOBJ ob = SelectObject(m, br), op = SelectObject(m, pn);
    if(!wb.radius) rad=0;
    RoundRect(m, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(m, ob); SelectObject(m, op); DeleteObject(br); DeleteObject(pn);
}

static void draw_txt(HDC m, HFONT f, COLORREF col, RECT r, const char* s, UINT fl) {
    WCHAR w[768]={0}; MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 767); w[511] = L'\0';
    SelectObject(m, f); SetTextColor(m, col);
    DrawTextW(m, w, -1, &r, fl | DT_NOPREFIX);
}

static RECT setup_target(int i) {
    RECT buttons[]={g_rc_try,g_rc_stop_try,g_rc_verify,g_rc_open_dir,personalize_rc};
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
    draw_round(mem,personalize_rc,wb.radius,wb.panel,wb.border);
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
        draw_round(mem,card,10,wb.surface,wb.border);
        wb_symbol(mem,icons,(RECT){36,y,82,y+66},symbols[i],c->selected?wb.accent:wb.muted);
        draw_txt(mem,g_sf_b,wb.text,(RECT){94,y+9,W-110,y+32},c->title,DT_LEFT|DT_SINGLELINE|DT_VCENTER);
        draw_txt(mem,g_sf_n,wb.muted,(RECT){94,y+32,W-110,y+56},c->summary,DT_LEFT|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
        RECT box={W-72,y+22,W-50,y+44};
        if(c->present) {
            draw_round(mem,box,6,c->selected?wb.accent:wb.panel,c->selected?wb.accent:wb.muted);
            if(c->selected) wb_symbol(mem,g_sf_b,box,0x2713,wb.on_accent);
        } else draw_txt(mem,g_sf_s,wb.warn,(RECT){W-106,y,W-34,y+66},"Missing",DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    }
    DeleteObject(icons);

    // Action Bar
    int by = H - 84;
    g_rc_try      = (RECT){ 24,  by, 260, by + 36 };
    g_rc_stop_try = (RECT){ 270, by, 404, by + 36 };
    g_rc_verify   = (RECT){ 414, by, 610, by + 36 };
    g_rc_open_dir = (RECT){ 620, by, 780, by + 36 };

    draw_round(mem, g_rc_try,      7, wb.accent, wb.accent);
    draw_round(mem, g_rc_stop_try, 7, g_try_cnt > 0 ? wb.panel : wb.panel, g_try_cnt > 0 ? wb.error : wb.border);
    draw_round(mem, g_rc_verify,   7, wb.panel, wb.ok);
    draw_round(mem, g_rc_open_dir, 7, wb.panel, wb.border);

    char try_lbl[64];
    if (g_try_cnt > 0) snprintf(try_lbl, sizeof(try_lbl), "Try Active (%02d:%02d left)", g_try_rem_sec / 60, g_try_rem_sec % 60);
    else snprintf(try_lbl, sizeof(try_lbl), "Try for 15 minutes");
    draw_txt(mem, g_sf_b, wb.on_accent, g_rc_try, try_lbl, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    draw_txt(mem, g_sf_b, g_try_cnt > 0 ? wb.text : wb.muted, g_rc_stop_try, "End trial", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    draw_txt(mem, g_sf_b, wb.ok, g_rc_verify, "Verify files", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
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
            if (PtInRect(&g_rc_verify, pt)) { verify_manifest_now(hwnd); return 0; }
            if (PtInRect(&g_rc_open_dir, pt)) {
                WCHAR wd[512]; MultiByteToWideChar(CP_UTF8, 0, g_dist_dir, -1, wd, 511);
                ShellExecuteW(NULL, L"open", wd, NULL, NULL, SW_SHOWNORMAL);
                return 0;
            }
            return 0;
        }
        case WM_ERASEBKGND: return 1;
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
static int chosen, following, save_error;
static COLORREF swatches[6];
static COLORREF custom_colors[16];

static void editor_label(HDC dc,int y,const char *s,HFONT font,COLORREF ink) {
    draw_txt(dc,font,ink,(RECT){24,y,664,y+30},s,DT_SINGLELINE|DT_VCENTER);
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
        int active=id==1 || id==chosen || (id==27&&following) || (id==16&&wb.system_accent)
            || (id==23&&wb.hide) || (id==24&&wb.glass);
        WCHAR label[64]={0};
        GetWindowTextW(d->hwndItem,label,64);
        RECT r=d->rcItem;
        HDC dc=d->hDC;
        SetDCBrushColor(dc,wb.bg); FillRect(dc,&r,GetStockObject(DC_BRUSH));
        int preset=id>=10&&id<16;
        COLORREF fill=active?(preset?wb.selection:wb.accent):wb.panel;
        COLORREF edge=(d->itemState&ODS_FOCUS)?wb.text:active?wb.accent:wb.border;
        draw_round(dc,r,wb.radius,fill,edge);
        if(preset) {
            draw_round(dc,(RECT){8,12,20,24},12,swatches[id-10],wb.muted);
            r.left+=17;
        }
        SelectObject(dc,g_sf_n);
        SetBkMode(dc,TRANSPARENT);
        SetTextColor(dc,active&&!preset?wb.on_accent:wb.text);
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
        editor_label(dc,14,"Personalization",g_sf_h,wb.text);
        draw_round(dc,(RECT){8,20,12,40},4,wb.accent,wb.accent);
        draw_round(dc,(RECT){24,56,656,158},wb.radius,wb.surface,wb.border);
        draw_txt(dc,g_sf_b,wb.text,(RECT){44,68,614,98},"WinBlood   /   Files",DT_VCENTER|DT_SINGLELINE);
        draw_txt(dc,g_sf_n,wb.muted,(RECT){44,100,470,142},"Home    /    Documents    /    Projects",DT_VCENTER|DT_SINGLELINE);
        draw_round(dc,(RECT){480,101,634,137},wb.radius,wb.accent,wb.accent);
        draw_txt(dc,g_sf_b,wb.on_accent,(RECT){480,101,634,137},"New folder",DT_VCENTER|DT_CENTER|DT_SINGLELINE);
        editor_label(dc,170,"Appearance",g_sf_b,wb.text);
        editor_label(dc,253,"Accent and corners",g_sf_b,wb.text);
        editor_label(dc,336,"Optional desktop bar",g_sf_b,wb.text);
        editor_label(dc,465,save_error?"Could not save theme.json. Check folder permissions and retry.":"Reopen apps to apply changes. Bar settings only apply when you launch Bar.",g_sf_n,save_error?wb.error:wb.muted);
        EndPaint(h,&ps); return 0;
    }
    }
    return DefWindowProcW(h,msg,w,l);
}

static void editor_button(int id,int x,int y,int width,const WCHAR *label) {
    HWND b=GetDlgItem(editor,id);
    if(!b) {
        b=CreateWindowExW(0,L"BUTTON",label,WS_VISIBLE|WS_CHILD|WS_TABSTOP|BS_OWNERDRAW,
            x,y,width,36,editor,(HMENU)(INT_PTR)id,GetModuleHandleW(NULL),NULL);
        SendMessageW(b,WM_SETFONT,(WPARAM)g_sf_n,FALSE);
    } else SetWindowTextW(b,label);
}

uint64_t wb_setup_edit(uint8_t selected,const uint8_t *colors,size_t len,uint8_t follow,uint8_t failed) {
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
        editor=CreateWindowExW(WS_EX_CONTROLPARENT,wc.lpszClassName,L"WinBlood Personalization",
            WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX|WS_CLIPCHILDREN,CW_USEDEFAULT,CW_USEDEFAULT,696,610,NULL,NULL,wc.hInstance,NULL);
        if(!editor) return 0;
    }
    command=0; following=follow; save_error=failed; chosen=follow?-1:selected;
    DwmSetWindowAttribute(editor,DWMWA_USE_IMMERSIVE_DARK_MODE,&wb.dark,sizeof(BOOL));
    const WCHAR *titles[]={L"Blood",L"Mint",L"Light",L"Terminal",L"Ruby",L"Classic",L"Windows"};
    for(int i=0;i<6;i++) {
        editor_button(10+i,24+i*91,205,86,titles[i]);
        swatches[i]=RGB(colors[3*i],colors[3*i+1],colors[3*i+2]);
    }
    editor_button(27,570,205,86,titles[6]);
    editor_button(17,24,288,152,L"Preset accent");
    editor_button(16,184,288,152,L"Windows accent");
    editor_button(25,344,288,152,L"Custom color…");
    editor_button(18,504,288,152,wb.radius?L"Rounded":L"Square");
    editor_button(19,24,371,152,wb.bottom?L"Bottom":L"Top");
    editor_button(20,184,371,152,wb.centered?L"Centered":L"Left aligned");
    WCHAR label[64];
    swprintf(label,64,L"Height  %d px",wb.height); editor_button(21,344,371,152,label);
    swprintf(label,64,L"Opacity  %d%%",wb.opacity); editor_button(22,504,371,152,label);
    editor_button(23,24,418,152,wb.hide?L"Auto-hide on":L"Auto-hide off");
    editor_button(24,184,418,152,wb.glass?L"Glass on":L"Glass off");
    editor_button(26,344,418,312,L"Windows color settings");
    editor_button(2,344,510,152,L"Cancel");
    editor_button(1,504,510,152,L"Save");
    if(!IsWindowVisible(editor)) { ShowWindow(editor,SW_SHOW); SetFocus(GetDlgItem(editor,10)); }
    RedrawWindow(editor,NULL,NULL,RDW_INVALIDATE|RDW_ALLCHILDREN|RDW_UPDATENOW);
    MSG msg;
    while(!command&&GetMessageW(&msg,NULL,0,0)>0) {
        if(msg.message==WM_KEYDOWN&&msg.wParam==VK_RETURN) SendMessageW(editor,WM_COMMAND,GetDlgCtrlID(GetFocus()),0);
        else if(!IsDialogMessageW(editor,&msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    return command==2?0:command;
}
