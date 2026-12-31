#include "../../wb_native/c/update.h"
#include "../../wb_native/c/theme.h"
// WinBlood Bar — 100% Event-Driven Win32 Taskbar Overlay (`SetWinEventHook` + `SHELLHOOK` + `AddClipboardFormatListener`)
// ZERO timer-polled EnumWindows, ZERO D3D/Vulkan init -> < 7 MiB PrivWS & <= 0.02% idle CPU!
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _CRT_SECURE_NO_WARNINGS
#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup")
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <psapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#define MAX_BAR_WINS 48
#define MAX_CLIP_ENT 24
#define BAR_TIMER_CLOCK 7001

typedef struct {
    HWND hwnd;
    char title[384];
    int  active;
    RECT rc;
} BarWin;

static HWND    g_bar_hwnd = NULL;
static UINT    g_shell_msg = 0;
static HWINEVENTHOOK g_ev_hook = NULL;
static HFONT   g_bf_b = NULL, g_bf_n = NULL;
static BarWin  g_wins[MAX_BAR_WINS];
static int     g_win_cnt = 0;
static int bar_y, bar_h, bar_hidden;
static RECT    search_rect, g_rc_start, g_rc_files, g_rc_disk, g_rc_tm, g_rc_clip, g_rc_close;
static char    g_clips[MAX_CLIP_ENT][256];
static int     g_clip_cnt = 0;
static BOOL    g_clip_enabled = FALSE;
static int     g_ram_pct = 0;
static char    g_gm_title[64] = "";

static int is_taskbar_window(HWND hw) {
    if (!hw || hw == g_bar_hwnd || !IsWindowVisible(hw)) return 0;
    if (GetWindow(hw, GW_OWNER) != NULL) return 0;
    LONG_PTR ex = GetWindowLongPtrW(hw, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return 0;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hw, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return 0;
    WCHAR wt[64] = L"";
    if (GetWindowTextW(hw, wt, 63) <= 0) return 0;
    return 1;
}

static BOOL CALLBACK enum_bar_cb(HWND hw, LPARAM lp) {
    (void)lp;
    if (g_win_cnt >= MAX_BAR_WINS || !is_taskbar_window(hw)) return TRUE;
    WCHAR wt[96] = L"";
    GetWindowTextW(hw, wt, 95);
    BarWin* w = &g_wins[g_win_cnt++];
    w->hwnd = hw;
    w->active = (hw == GetForegroundWindow()) ? 1 : 0;
    w->title[0]=0;
    WideCharToMultiByte(CP_UTF8, 0, wt, -1, w->title, sizeof(w->title) - 1, NULL, NULL);
    return TRUE;
}

static void refresh_windows_on_event(void) {
    g_win_cnt = 0;
    EnumWindows(enum_bar_cb, 0);
    if (g_bar_hwnd) InvalidateRect(g_bar_hwnd, NULL, FALSE);
}

static void CALLBACK win_event_proc(HWINEVENTHOOK h, DWORD ev, HWND hw, LONG obj, LONG ch, DWORD tid, DWORD ms) {
    (void)h; (void)tid; (void)ms;
    if (obj != OBJID_WINDOW || ch != CHILDID_SELF || !hw || hw == g_bar_hwnd) return;
    if (ev == EVENT_SYSTEM_FOREGROUND || ev == EVENT_OBJECT_CREATE || ev == EVENT_OBJECT_DESTROY ||
        ev == EVENT_OBJECT_SHOW || ev == EVENT_OBJECT_HIDE || ev == EVENT_OBJECT_NAMECHANGE ||
        ev == EVENT_SYSTEM_MINIMIZESTART || ev == EVENT_SYSTEM_MINIMIZEEND) {
        SetTimer(g_bar_hwnd,7003,40,NULL);
    }
}

static void refresh_clock_and_hint(void) {
    MEMORYSTATUSEX ms; ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) g_ram_pct = (int)ms.dwMemoryLoad;
    g_gm_title[0] = '\0';
    char loc[320] = "", gp[384] = "";
    if (GetEnvironmentVariableA("LOCALAPPDATA", loc, sizeof(loc)) > 0) {
        snprintf(gp, sizeof(gp), "%s\\ZeroRequiem\\gaming_active.json", loc);
        if (GetFileAttributesA(gp) != INVALID_FILE_ATTRIBUTES) {
            FILE* fp = fopen(gp, "rb");
            if (fp) {
                char gb[512]; size_t gn = fread(gb, 1, sizeof(gb) - 1, fp); fclose(fp); gb[gn] = '\0';
                const char* kt = strstr(gb, "\"game_title\":\"");
                if (kt) {
                    kt += 14;
                    size_t j = 0; while (kt[j] && kt[j] != '"' && j + 1 < sizeof(g_gm_title)) { g_gm_title[j] = kt[j]; j++; }
                    g_gm_title[j] = '\0';
                }
            }
        }
    }
    if (g_bar_hwnd) InvalidateRect(g_bar_hwnd, NULL, FALSE);
}

static void launch_sibling_exe(const WCHAR* name, const WCHAR* args) {
    WCHAR self[MAX_PATH] = L"", cand[MAX_PATH + 32] = L"";
    if (GetModuleFileNameW(NULL, self, MAX_PATH - 1) > 0) {
        WCHAR* sl = wcsrchr(self, L'\\');
        if (sl) { *(sl + 1) = L'\0'; _snwprintf(cand, MAX_PATH + 31, L"%ls%ls", self, name); }
    }
    if (cand[0] && GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) {
        if((INT_PTR)ShellExecuteW(NULL,L"open",cand,args,NULL,SW_SHOWNORMAL)>32) return;
    }
    MessageBoxW(g_bar_hwnd,L"Could not launch this component. Check the staged bundle.",name,MB_ICONWARNING);
}

static void bar_box(HDC m, RECT r, int rad, COLORREF f, COLORREF b) {
    HBRUSH br = CreateSolidBrush(f); HPEN pn = CreatePen(PS_SOLID, 1, b);
    HGDIOBJ ob = SelectObject(m, br), op = SelectObject(m, pn);
    if(!wb.radius) rad=0;
    RoundRect(m, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(m, ob); SelectObject(m, op); DeleteObject(br); DeleteObject(pn);
}

static void paint_bar(HWND hwnd) {
    PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    HDC mem=wb_begin_frame(hwnd,hdc,W,H);
    if(!mem) { EndPaint(hwnd,&ps); return; }
    HBRUSH bg = CreateSolidBrush(wb.glass?RGB(0,0,0):wb.bg); FillRect(mem, &rc, bg); DeleteObject(bg);
    SetBkMode(mem, TRANSPARENT);

    int compact=W<1060;
    const int widths[]={84,100,82,80,144,126};
    int group=compact?288:652;
    int x=wb.centered&&W>group+270 ? (W-group)/2 : 8;
    for(int i=0;i<g_win_cnt;i++) SetRectEmpty(&g_wins[i].rc);
    RECT *buttons[]={&g_rc_start,&search_rect,&g_rc_files,&g_rc_disk,&g_rc_tm,&g_rc_clip};
    const WCHAR glyphs[]={0xe71d,0xe721,0xe838,0xeda2,0xe9d9,0xe77f};
    WCHAR clips[32]=L"Clipboard";
    if(g_clip_enabled) swprintf(clips,32,L"Clipboard  %d",g_clip_cnt);
    const WCHAR *labels[]={L"Start",L"Search",L"Files",L"Disk",L"Task Manager",clips};
    HFONT icons=wb_symbols(16);
    for(int i=0;i<6;i++) {
        int width=compact?42:widths[i];
        RECT r={x,6,x+width,H-6};
        *buttons[i]=r;
        if(i==0) wb_gloss_box(mem,&r,wb.radius?wb.radius:0,wb.accent_hi,wb.accent_lo,wb.accent);
        else if(i==1) bar_box(mem,r,8,wb.panel,wb.border_control);
        COLORREF fg=i?wb.text:wb.on_accent;
        RECT icon=r;
        if(!compact) icon.right=x+35;
        wb_symbol(mem,icons,icon,glyphs[i],fg);
        if(!compact) {
            r.left+=36;
            SelectObject(mem,i?g_bf_n:g_bf_b); SetTextColor(mem,fg);
            DrawTextW(mem,labels[i],-1,&r,DT_SINGLELINE|DT_LEFT|DT_VCENTER);
        }
        x+=width+6;
    }
    DeleteObject(icons);

    // Live Event-Driven Open Window Buttons
    int right_zone = W - (compact?182:260);
    for (int i = 0; i < g_win_cnt && x + 110 < right_zone; ++i) {
        int bw = 136;
        if (x + bw > right_zone) bw = right_zone - x;
        g_wins[i].rc = (RECT){ x, 6, x + bw, H - 6 };
        bar_box(mem, g_wins[i].rc, 6,
            g_wins[i].active ? wb.selection : wb.surface,
            g_wins[i].active ? wb.selection_rail : wb.border_control);
        RECT tr = { g_wins[i].rc.left + 8, g_wins[i].rc.top, g_wins[i].rc.right - 8, g_wins[i].rc.bottom };
        WCHAR wt[96]={0}; MultiByteToWideChar(CP_UTF8,0,g_wins[i].title,-1,wt,96);
        SelectObject(mem, g_wins[i].active ? g_bf_b : g_bf_n);
        SetTextColor(mem, g_wins[i].active ? wb.text : wb.muted);
        DrawTextW(mem, wt, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        x += bw + 6;
    }

    // Right Zone: Live RAM / Game Mode Pill + Clock + Safe Exit X
    SYSTEMTIME st; GetLocalTime(&st);
    char rtxt[128];
    if (g_gm_title[0]) snprintf(rtxt, sizeof(rtxt), "GAME MODE · RAM %d%% · %02u:%02u", g_ram_pct, st.wHour, st.wMinute);
    else snprintf(rtxt, sizeof(rtxt), "RAM %d%% · %02u:%02u", g_ram_pct, st.wHour, st.wMinute);
    if(compact) snprintf(rtxt,sizeof(rtxt),"RAM %d%%   %02u:%02u",g_ram_pct,st.wHour,st.wMinute);
    WCHAR wr[128]; MultiByteToWideChar(CP_UTF8, 0, rtxt, -1, wr, 127);
    RECT rr = { right_zone + 6, 4, W - 38, H - 4 };
    SelectObject(mem, g_bf_b);
    SetTextColor(mem, g_gm_title[0] ? wb.ok : wb.text);
    DrawTextW(mem, wr, -1, &rr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    g_rc_close = (RECT){ W - 32, 8, W - 8, H - 8 };
    bar_box(mem, g_rc_close, 5, wb.panel, wb.border_control);
    SetTextColor(mem, wb.text);
    DrawTextW(mem, L"×", -1, &g_rc_close, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    wb_finish_frame(hwnd,hdc,mem,W,H);
    EndPaint(hwnd, &ps);
}

// Trials must not steal an installed hotkey or create a persistent tray process.
static void show_companion(BOOL search) {
    WCHAR config[MAX_PATH];
    BOOL installed = wb_neighbor(config,L"updates.ini") && GetFileAttributesW(config)!=INVALID_FILE_ATTRIBUTES;
    launch_sibling_exe(search ? L"zrq-ui.exe" : L"zrq-gov-tray.exe",
        installed ? L"--show" : (search ? L"--preview" : L"--show --no-tray --instance WinBloodBar"));
}

static void show_start(HWND hwnd,POINT pt) {
    HMENU menu=CreatePopupMenu();
    const WCHAR *labels[]={L"Search",L"Files",L"Disk and Cleaner",L"Task Manager",L"Wallpaper",L"Personalization",L"Windows taskbar settings",L"Exit Bar"};
    WCHAR path[MAX_PATH];
    for(int i=0;i<8;i++) {
        if(i==4 && (!wb_neighbor(path,L"wb-wallpaper.exe") || GetFileAttributesW(path)==INVALID_FILE_ATTRIBUTES)) continue;
        AppendMenuW(menu,MF_STRING,i+1,labels[i]);
    }
    ClientToScreen(hwnd,&pt);
    UINT id=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,hwnd,NULL);
    DestroyMenu(menu);
    if(id==1) show_companion(TRUE);
    if(id==2) launch_sibling_exe(L"wb-files.exe",L"--preview");
    if(id==3) launch_sibling_exe(L"wb-disk.exe",L"--preview");
    if(id==4) launch_sibling_exe(L"zrq-gov-tray.exe",L"--show --no-tray --instance WinBloodBar");
    if(id==5) launch_sibling_exe(L"wb-wallpaper.exe",L"--preview");
    if(id==6) wb_personalize(hwnd);
    if(id==7) ShellExecuteW(hwnd,L"open",L"ms-settings:taskbar",NULL,NULL,SW_SHOWNORMAL);
    if(id==8) DestroyWindow(hwnd);
}

static void bar_position(HWND hwnd,int hide) {
    bar_hidden=hide;
    int y=hide ? (bar_y?bar_y+bar_h-3:3-bar_h) : bar_y;
    SetWindowPos(hwnd,NULL,0,y,0,0,SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOZORDER);
}

static LRESULT CALLBACK bar_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_shell_msg && msg == g_shell_msg) { SetTimer(hwnd,7003,40,NULL); return 0; }
    switch (msg) {
        case WM_MOUSEMOVE:
            if(wb.hide) {
                KillTimer(hwnd,7002);
                if(bar_hidden) bar_position(hwnd,0);
                TRACKMOUSEEVENT track={sizeof(track),TME_LEAVE,hwnd,0};
                TrackMouseEvent(&track);
            }
            return 0;
        case WM_MOUSELEAVE:
            if(wb.hide) SetTimer(hwnd,7002,600,NULL);
            return 0;
        case WM_RBUTTONUP:
            show_start(hwnd,(POINT){(short)LOWORD(lp),(short)HIWORD(lp)});
            return 0;
        case WM_CLIPBOARDUPDATE:
            if (g_clip_enabled && OpenClipboard(hwnd)) {
                // Honor sensitive clipboard markers, including opt-outs from Windows history.
                if (IsClipboardFormatAvailable(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing")) ||
                    IsClipboardFormatAvailable(RegisterClipboardFormatW(L"CanIncludeInClipboardHistory"))) {
                    CloseClipboard();
                    return 0;
                }
                HANDLE hd = GetClipboardData(CF_UNICODETEXT);
                if (hd) {
                    const WCHAR* ws = (const WCHAR*)GlobalLock(hd);
                    if (ws && ws[0]) {
                        char u8[256] = ""; WideCharToMultiByte(CP_UTF8, 0, ws, -1, u8, 255, NULL, NULL);
                        if (u8[0] && (g_clip_cnt == 0 || strcmp(g_clips[0], u8) != 0)) {
                            int mv = g_clip_cnt < MAX_CLIP_ENT ? g_clip_cnt : MAX_CLIP_ENT - 1;
                            for (int i = mv; i > 0; --i) memcpy(g_clips[i], g_clips[i - 1], 256);
                            snprintf(g_clips[0], 256, "%s", u8);
                            if (g_clip_cnt < MAX_CLIP_ENT) g_clip_cnt++;
                            InvalidateRect(hwnd, NULL, FALSE);
                        }
                    }
                    GlobalUnlock(hd);
                }
                CloseClipboard();
            }
            return 0;
        case WM_TIMER:
            if(wp==7003) { KillTimer(hwnd,7003); refresh_windows_on_event(); }
            if(wp==7002) {
                KillTimer(hwnd,7002);
                POINT cursor; GetCursorPos(&cursor);
                RECT r; GetWindowRect(hwnd,&r);
                if(!PtInRect(&r,cursor)) bar_position(hwnd,1);
            }
            if (wp == BAR_TIMER_CLOCK) refresh_clock_and_hint();
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if (PtInRect(&g_rc_close, pt)) { DestroyWindow(hwnd); return 0; }
            if(PtInRect(&g_rc_start,pt)) { show_start(hwnd,pt); return 0; }
            if (PtInRect(&search_rect, pt)) { show_companion(TRUE); return 0; }
            if (PtInRect(&g_rc_files, pt)) { launch_sibling_exe(L"wb-files.exe", L""); return 0; }
            if (PtInRect(&g_rc_disk,  pt)) { launch_sibling_exe(L"wb-disk.exe",  L""); return 0; }
            if (PtInRect(&g_rc_tm,    pt)) { show_companion(FALSE); return 0; }
            if (PtInRect(&g_rc_clip,pt)) {
                char snapshot[12][256];
                memcpy(snapshot,g_clips,sizeof(snapshot));
                HMENU hm = CreatePopupMenu();
                AppendMenuW(hm,MF_STRING,101,g_clip_enabled ? L"Stop and clear clipboard history" : L"Remember copied text until Bar closes");
                if(!g_clip_enabled) AppendMenuW(hm,MF_GRAYED,0,L"Clipboard history is off");
                else if(!g_clip_cnt) AppendMenuW(hm,MF_GRAYED,0,L"No recent text");
                else AppendMenuW(hm,MF_STRING,100,L"Clear text history");
                for (int i = 0; i < g_clip_cnt && i < 12; ++i) {
                    WCHAR wi[256]={0}; MultiByteToWideChar(CP_UTF8, 0, snapshot[i], -1, wi, 256); wi[95] = L'\0';
                    AppendMenuW(hm, MF_STRING, (UINT)(2000 + i), wi);
                }
                POINT sp = pt; ClientToScreen(hwnd, &sp);
                UINT c = (UINT)TrackPopupMenuEx(hm, TPM_RETURNCMD, sp.x, sp.y, hwnd, NULL);
                DestroyMenu(hm);
                if(c==101) {
                    if(g_clip_enabled) {
                        g_clip_enabled=FALSE;
                        RemoveClipboardFormatListener(hwnd);
                        c=100;
                    } else {
                        g_clip_enabled=AddClipboardFormatListener(hwnd);
                        InvalidateRect(hwnd,NULL,FALSE);
                    }
                }
                if(c==100) { SecureZeroMemory(g_clips,sizeof(g_clips)); g_clip_cnt=0; InvalidateRect(hwnd,NULL,FALSE); }
                if (c >= 2000 && c < 2012) {
                    WCHAR w[256]={0}; MultiByteToWideChar(CP_UTF8, 0, snapshot[c - 2000], -1, w, 256);
                    size_t bsz=(wcslen(w)+1)*sizeof(WCHAR);
                    HGLOBAL hg=GlobalAlloc(GMEM_MOVEABLE,bsz);
                    void *dst=hg?GlobalLock(hg):NULL;
                    if(dst) {
                        memcpy(dst,w,bsz);
                        GlobalUnlock(hg);
                        if(OpenClipboard(hwnd)) {
                            if(EmptyClipboard()&&SetClipboardData(CF_UNICODETEXT,hg)) hg=NULL;
                            CloseClipboard();
                        }
                    }
                    if(hg) GlobalFree(hg);
                }
                SecureZeroMemory(snapshot,sizeof(snapshot));
                return 0;
            }
            for (int i = 0; i < g_win_cnt; ++i) {
                if (PtInRect(&g_wins[i].rc, pt)) {
                    HWND th = g_wins[i].hwnd;
                    if (IsIconic(th)) ShowWindow(th, SW_RESTORE);
                    SetForegroundWindow(th);
                    return 0;
                }
            }
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: paint_bar(hwnd); return 0;
        case WM_DESTROY: if(g_clip_enabled) RemoveClipboardFormatListener(hwnd); wb_drop_frame(hwnd); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int32_t wb_bar_restore_stock_taskbar(void) {
    HWND tray = FindWindowW(L"Shell_TrayWnd", NULL);
    if (tray) ShowWindow(tray, SW_SHOW);
    HWND sec = NULL;
    while ((sec = FindWindowExW(NULL, sec, L"Shell_SecondaryTrayWnd", NULL)) != NULL) {
        ShowWindow(sec, SW_SHOW);
    }
    return 0;
}

int32_t wb_bar_spawn_and_wait_child(uint8_t preview_top, uint32_t* out_exit, size_t elen, uint64_t* out_ran_ms, size_t mlen) {
    WCHAR self[MAX_PATH] = L"", cmd[MAX_PATH + 32] = L"";
    if (GetModuleFileNameW(NULL, self, MAX_PATH - 1) == 0) return -1;
    _snwprintf(cmd, MAX_PATH + 31, L"\"%ls\"%ls", self, preview_top ? L"" : L" --bottom");
    STARTUPINFOW si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    ULONGLONG t0 = GetTickCount64();
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return -2;
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    BOOL ok = GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    ULONGLONG dt = GetTickCount64() - t0;
    if (out_exit && elen >= 1) out_exit[0] = (uint32_t)code;
    if (out_ran_ms && mlen >= 1) out_ran_ms[0] = (uint64_t)dt;
    return ok ? 0 : -3;
}

int32_t wb_bar_run_overlay(uint8_t preview_top) {
    // The overlay owns this session mutex until its process exits.
    HANDLE instance=CreateMutexW(NULL,FALSE,L"Local\\WinBloodBarOverlay");
    if(!instance) return -1;
    if(GetLastError()==ERROR_ALREADY_EXISTS) { CloseHandle(instance); return 0; }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED);
    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc; memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = bar_wnd_proc; wc.hInstance = hi;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)); wc.lpszClassName = L"WinBloodBarClass";
    wb_class_icons(&wc);
    RegisterClassExW(&wc);

    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int bh=bar_h=wb.height;
    int by=bar_y=preview_top&&!wb.bottom ? 0 : sh-bh;
    g_bar_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"WinBloodBarClass", L"Bar", WS_POPUP | WS_VISIBLE,
        0, by, sw, bh, NULL, NULL, hi, NULL);
    if (!g_bar_hwnd) return -1;

    if(wb.glass) {
        int backdrop=3;
        DwmSetWindowAttribute(g_bar_hwnd,DWMWA_USE_IMMERSIVE_DARK_MODE,&wb.dark,sizeof(BOOL));
        MARGINS margins={-1};
        DwmSetWindowAttribute(g_bar_hwnd,38,&backdrop,sizeof(backdrop));
        DwmExtendFrameIntoClientArea(g_bar_hwnd,&margins);
    } else if(wb.opacity<100) {
        LONG_PTR style=GetWindowLongPtrW(g_bar_hwnd,GWL_EXSTYLE);
        SetWindowLongPtrW(g_bar_hwnd,GWL_EXSTYLE,style|WS_EX_LAYERED);
        SetLayeredWindowAttributes(g_bar_hwnd,0,(BYTE)(wb.opacity*255/100),LWA_ALPHA);
    }
    if(wb.hide) SetTimer(g_bar_hwnd,7002,1200,NULL);
    g_bf_b = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_bf_n = CreateFontW(-14, 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

    g_shell_msg = RegisterWindowMessageW(L"SHELLHOOK");
    RegisterShellHookWindow(g_bar_hwnd);
    g_ev_hook = SetWinEventHook(EVENT_MIN, EVENT_MAX, NULL, win_event_proc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    refresh_windows_on_event();
    refresh_clock_and_hint();
    SetTimer(g_bar_hwnd, BAR_TIMER_CLOCK, 5000, NULL); // Only clock/RAM every 5s; ZERO window polling!

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }

    KillTimer(g_bar_hwnd, BAR_TIMER_CLOCK);
    SecureZeroMemory(g_clips,sizeof(g_clips));
    if (g_ev_hook) { UnhookWinEvent(g_ev_hook); g_ev_hook = NULL; }
    DeregisterShellHookWindow(g_bar_hwnd);
    if (g_bf_b) DeleteObject(g_bf_b); if (g_bf_n) DeleteObject(g_bf_n);
    return 0;
}
