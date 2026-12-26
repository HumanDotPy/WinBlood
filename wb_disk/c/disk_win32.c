#include "../../wb_native/c/theme.h"
// WinBlood Disk — Narrow Win32 Tree Scanner & Interactive Squarified Treemap UI (`wb_disk_*`)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _CRT_SECURE_NO_WARNINGS
#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup")
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

static void sum_subtree(const WCHAR* dir, uint64_t* out_bytes, uint64_t* out_files, int depth) {
    if (depth > 16) return;
    WCHAR pat[1080];
    size_t L = wcslen(dir);
    if (L > 0 && dir[L - 1] == L'\\') _snwprintf(pat, 1079, L"%ls*", dir);
    else _snwprintf(pat, 1079, L"%ls\\*", dir);
    pat[1079] = L'\0';
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')))
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue; // never loop junctions!
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            WCHAR sub[1080];
            if (L > 0 && dir[L - 1] == L'\\') _snwprintf(sub, 1079, L"%ls%ls", dir, fd.cFileName);
            else _snwprintf(sub, 1079, L"%ls\\%ls", dir, fd.cFileName);
            sub[1079] = L'\0';
            sum_subtree(sub, out_bytes, out_files, depth + 1);
        } else {
            *out_bytes += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            *out_files += 1;
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

int32_t wb_disk_scan_children_tsv(const uint8_t* root_u8, size_t rlen, uint8_t* out_buf, size_t out_cap) {
    if (!root_u8 || rlen == 0 || !out_buf || out_cap < 32) return 0;
    char root[1024]; size_t n = rlen < 1023 ? rlen : 1023;
    memcpy(root, root_u8, n); root[n] = '\0';
    WCHAR wroot[1024], wpat[1060];
    if (MultiByteToWideChar(CP_UTF8, 0, root, -1, wroot, 1023) <= 0) return 0;
    size_t L = wcslen(wroot);
    if (L > 0 && wroot[L - 1] == L'\\') _snwprintf(wpat, 1059, L"%ls*", wroot);
    else _snwprintf(wpat, 1059, L"%ls\\*", wroot);
    wpat[1059] = L'\0';

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW(wpat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (hf == INVALID_HANDLE_VALUE) return 0;

    char* dst = (char*)out_buf; size_t pos = 0;
    do {
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')))
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char un[260], ufull[1060];
        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, un, sizeof(un) - 1, NULL, NULL) <= 0) continue;
        snprintf(ufull, sizeof(ufull), "%s%s%s", root, (root[strlen(root) - 1] == '\\') ? "" : "\\", un);
        uint64_t b = 0, fc = 0;
        int is_d = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
        if (is_d) {
            WCHAR sub[1080];
            if (L > 0 && wroot[L - 1] == L'\\') _snwprintf(sub, 1079, L"%ls%ls", wroot, fd.cFileName);
            else _snwprintf(sub, 1079, L"%ls\\%ls", wroot, fd.cFileName);
            sub[1079] = L'\0';
            sum_subtree(sub, &b, &fc, 1);
        } else {
            b = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            fc = 1;
        }
        if (pos + strlen(un) + strlen(ufull) + 64 >= out_cap) break;
        pos += (size_t)snprintf(dst + pos, out_cap - pos, "%s\t%s\t%llu\t%llu\t%d\n",
            un, ufull, (unsigned long long)b, (unsigned long long)fc, is_d);
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
    dst[pos] = '\0';
    return (int32_t)pos;
}

typedef struct {
    char name[128], path[512];
    uint64_t bytes, files;
    int is_dir;
    RECT rc;
} TmTile;

static RECT cleaner, parent_button, ranking[10];
static int ranking_start;
static HWND disk_window;
static int selected_tile, request_clean;
static TmTile g_tiles[128];
static int    g_tile_cnt = 0;
static char   g_cur_root[512] = "C:\\";
static uint64_t g_tot_bytes = 0, g_scan_ms = 0;
static HFONT  g_df_b = NULL, g_df_s = NULL;

static int cmp_tile(const void* a, const void* b) {
    const TmTile* x = (const TmTile*)a; const TmTile* y = (const TmTile*)b;
    return (x->bytes > y->bytes) ? -1 : (x->bytes < y->bytes ? 1 : 0);
}

static void disk_rescan(const char* root) {
    ULONGLONG t0 = GetTickCount64();
    snprintf(g_cur_root, sizeof(g_cur_root), "%s", root);
    char* buf = (char*)malloc(131072);
    selected_tile=0; ranking_start=0;
    g_tile_cnt = 0; g_tot_bytes = 0;
    if (buf) {
        int32_t n = wb_disk_scan_children_tsv((const uint8_t*)root, strlen(root), (uint8_t*)buf, 131072);
        if (n > 0) {
            char* p = buf;
            while (*p && g_tile_cnt < 128) {
                char* nl = strchr(p, '\n'); if (nl) *nl = '\0';
                char* c1 = strchr(p, '\t');
                if (c1) {
                    *c1++ = '\0';
                    char* c2 = strchr(c1, '\t');
                    if (c2) {
                        *c2++ = '\0';
                        char* c3 = strchr(c2, '\t');
                        if (c3) {
                            *c3++ = '\0';
                            char* c4 = strchr(c3, '\t');
                            if (c4) *c4++ = '\0';
                            TmTile* t = &g_tiles[g_tile_cnt];
                            snprintf(t->name, sizeof(t->name), "%s", p);
                            snprintf(t->path, sizeof(t->path), "%s", c1);
                            t->bytes = _strtoui64(c2, NULL, 10);
                            t->files = _strtoui64(c3, NULL, 10);
                            t->is_dir = (c4 && *c4 == '1') ? 1 : 0;
                            if (t->bytes > 0) { g_tot_bytes += t->bytes; g_tile_cnt++; }
                        }
                    }
                }
                if (!nl) break;
                p = nl + 1;
            }
        }
        free(buf);
    }
    if (g_tile_cnt > 1) qsort(g_tiles, (size_t)g_tile_cnt, sizeof(TmTile), cmp_tile);
    g_scan_ms = GetTickCount64() - t0;
}

static void fmt_gb(uint64_t b, char* out, size_t cap) {
    if (b >= 1073741824ULL) snprintf(out, cap, "%.2f GB", (double)b / 1073741824.0);
    else if (b >= 1048576ULL) snprintf(out, cap, "%.1f MB", (double)b / 1048576.0);
    else snprintf(out, cap, "%llu KB", (unsigned long long)(b / 1024ULL));
}

static void paint_disk(HWND hwnd) {
    PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    HDC mem=wb_begin_frame(hwnd,hdc,W,H);
    if(!mem) { EndPaint(hwnd,&ps); return; }
    HBRUSH bg = CreateSolidBrush(wb.bg); FillRect(mem, &rc, bg); DeleteObject(bg);
    SetBkMode(mem, TRANSPARENT);

    HFONT icons=wb_symbols(18);
    parent_button=(RECT){16,16,54,52};
    wb_symbol(mem,icons,parent_button,0xe74a,wb.text);
    WCHAR path[520]={0};
    MultiByteToWideChar(CP_UTF8,0,g_cur_root,-1,path,520);
    RECT hr={64,10,W-202,38};
    SelectObject(mem,g_df_b); SetTextColor(mem,wb.text);
    DrawTextW(mem,path,-1,&hr,DT_SINGLELINE|DT_PATH_ELLIPSIS|DT_NOPREFIX|DT_VCENTER);
    char size[32]; fmt_gb(g_tot_bytes,size,sizeof(size));
    WCHAR status[160];
    swprintf(status,160,L"%hs   ·   %d items   ·   Scanned in %llu ms",size,g_tile_cnt,g_scan_ms);
    RECT sub={64,39,W-196,62};
    SelectObject(mem,g_df_s); SetTextColor(mem,wb.muted);
    DrawTextW(mem,status,-1,&sub,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
    cleaner=(RECT){W-188,18,W-18,54};
    SetDCBrushColor(mem,wb.panel);
    FillRect(mem,&cleaner,GetStockObject(DC_BRUSH));
    SetTextColor(mem,wb.accent);
    DrawTextW(mem,L"Scan temporary files",-1,&cleaner,DT_SINGLELINE|DT_CENTER|DT_VCENTER);
    int sidebar=W>=760?278:0;
    ZeroMemory(ranking,sizeof(ranking));
    if(sidebar) {
        int x=W-sidebar;
        RECT title={x+8,78,W-20,106};
        SetTextColor(mem,wb.text);
        SelectObject(mem,g_df_b);
        DrawTextW(mem,L"Space used",-1,&title,DT_SINGLELINE);
        int rows=(H-164)/48;
        if(rows>10) rows=10;
        if(ranking_start>g_tile_cnt-rows) ranking_start=g_tile_cnt-rows;
        if(ranking_start<0) ranking_start=0;
        for(int i=0;i<rows&&i+ranking_start<g_tile_cnt;i++) {
            int idx=i+ranking_start, y=110+i*48;
            TmTile *tile=&g_tiles[idx];
            ranking[i]=(RECT){x,y,W-16,y+46};
            if(idx==selected_tile) {
                SetDCBrushColor(mem,wb.panel);
                FillRect(mem,&ranking[i],GetStockObject(DC_BRUSH));
            }
            WCHAR name[130]={0}, bytes[40];
            MultiByteToWideChar(CP_UTF8,0,tile->name,-1,name,130);
            fmt_gb(tile->bytes,size,sizeof(size)); swprintf(bytes,40,L"%hs",size);
            SelectObject(mem,g_df_s);
            SetTextColor(mem,wb.text);
            RECT label={x+10,y+5,W-118,y+28}, value={W-116,y+5,W-26,y+28};
            DrawTextW(mem,name,-1,&label,DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
            DrawTextW(mem,bytes,-1,&value,DT_SINGLELINE|DT_RIGHT);
            RECT line={x+10,y+33,W-26,y+36};
            SetDCBrushColor(mem,wb.border);
            FillRect(mem,&line,GetStockObject(DC_BRUSH));
            line.right=line.left+1+(int)((line.right-line.left-1)*((double)tile->bytes/g_tot_bytes));
            SetDCBrushColor(mem,wb.accent);
            FillRect(mem,&line,GetStockObject(DC_BRUSH));
        }
    }
    DeleteObject(icons);
    RECT help={18,H-36,W-16,H-6};
    SetTextColor(mem,wb.muted);
    DrawTextW(mem,L"Open a folder to explore it. Right-click or press Backspace to go up.",-1,&help,DT_SINGLELINE|DT_END_ELLIPSIS);
    if(!g_tile_cnt) DrawTextW(mem,L"No data available",-1,&rc,DT_SINGLELINE|DT_CENTER|DT_VCENTER);
    const COLORREF kPal[4] = {
        wb.selection,wb.panel,wb.surface,wb.panel
    };
    int rx=18,ry=76,rw=W-34-sidebar,rh=H-122;
    int lim = g_tile_cnt < 36 ? g_tile_cnt : 36;
    uint64_t rem=0;
    for(int i=0;i<lim;i++) rem+=g_tiles[i].bytes;
    for(int i=0;i<lim;i++) SetRectEmpty(&g_tiles[i].rc);
    for (int i = 0; i < lim && rw > 2 && rh > 2 && rem > 0; ++i) {
        int horiz = (rw >= rh);
        RECT tr;
        if (horiz) {
            int tw = (i + 1 == lim) ? rw : (int)((g_tiles[i].bytes * (uint64_t)rw) / rem);
            if (tw < 2) tw = 2; if (tw > rw) tw = rw;
            tr = (RECT){ rx, ry, rx + tw - 2, ry + rh - 2 };
            rx += tw; rw -= tw;
        } else {
            int th = (i + 1 == lim) ? rh : (int)((g_tiles[i].bytes * (uint64_t)rh) / rem);
            if (th < 2) th = 2; if (th > rh) th = rh;
            tr = (RECT){ rx, ry, rx + rw - 2, ry + th - 2 };
            ry += th; rh -= th;
        }
        g_tiles[i].rc = tr;
        if (rem > g_tiles[i].bytes) rem -= g_tiles[i].bytes; else rem = 0;
        HBRUSH tb = CreateSolidBrush(kPal[i & 3]); FillRect(mem, &tr, tb); DeleteObject(tb);
        SetDCBrushColor(mem,i==selected_tile?wb.accent:wb.border);
        FrameRect(mem,&tr,GetStockObject(DC_BRUSH));
        if ((tr.right - tr.left) > 54 && (tr.bottom - tr.top) > 26) {
            char lb[192], sb[32]; fmt_gb(g_tiles[i].bytes, sb, sizeof(sb));
            snprintf(lb, sizeof(lb), "%s\n%s   ·   %.1f%%", g_tiles[i].name, sb, 100.0*g_tiles[i].bytes/g_tot_bytes);
            WCHAR wl[192]={0}; MultiByteToWideChar(CP_UTF8,0,lb,-1,wl,192);
            RECT lr = { tr.left + 6, tr.top + 4, tr.right - 4, tr.bottom - 4 };
            SelectObject(mem, g_df_s); SetTextColor(mem, wb.text);
            DrawTextW(mem, wl, -1, &lr, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }

    wb_finish_frame(hwnd,hdc,mem,W,H);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK disk_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_GETMINMAXINFO: ((MINMAXINFO*)lp)->ptMinTrackSize=(POINT){600,350}; return 0;
        case WM_SIZE: InvalidateRect(hwnd,NULL,FALSE); return 0;
        case WM_MOUSEWHEEL:
            ranking_start+=GET_WHEEL_DELTA_WPARAM(wp)>0?-3:3;
            InvalidateRect(hwnd,NULL,FALSE); return 0;
        case WM_KEYDOWN:
            if(wp==VK_BACK) return SendMessageW(hwnd,WM_RBUTTONDOWN,0,0);
            if(wp=='C') { request_clean=1; return 0; }
            if(!g_tile_cnt) return 0;
            if(wp==VK_LEFT||wp==VK_UP) { if(selected_tile>0) selected_tile--; }
            if(wp==VK_RIGHT||wp==VK_DOWN) {
                if(selected_tile+1<g_tile_cnt&&selected_tile<35&&!IsRectEmpty(&g_tiles[selected_tile+1].rc)) selected_tile++;
            }
            if(wp==VK_RETURN&&g_tiles[selected_tile].is_dir) disk_rescan(g_tiles[selected_tile].path);
            InvalidateRect(hwnd,NULL,FALSE);
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if(PtInRect(&parent_button,pt)) return SendMessageW(hwnd,WM_RBUTTONDOWN,0,0);
            for(int i=0;i<10;i++) if(PtInRect(&ranking[i],pt)&&ranking_start+i>=0&&ranking_start+i<g_tile_cnt) {
                selected_tile=ranking_start+i;
                if(g_tiles[selected_tile].is_dir) disk_rescan(g_tiles[selected_tile].path);
                InvalidateRect(hwnd,NULL,FALSE);
                return 0;
            }
            if(PtInRect(&cleaner,pt)) { request_clean=1; return 0; }
            for (int i = 0; i < g_tile_cnt && i < 36; ++i) {
                if (PtInRect(&g_tiles[i].rc, pt)) {
                    selected_tile=i;
                    if(g_tiles[i].is_dir) disk_rescan(g_tiles[i].path);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }
            return 0;
        }
        case WM_RBUTTONDOWN: {
            char p[512]; snprintf(p, sizeof(p), "%s", g_cur_root);
            size_t L = strlen(p); while (L > 3 && p[L - 1] == '\\') p[--L] = '\0';
            char* sl = strrchr(p, '\\');
            if (sl) { if (sl == p + 2 && p[1] == ':') sl[1] = '\0'; else *sl = '\0'; disk_rescan(p); InvalidateRect(hwnd, NULL, FALSE); }
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: paint_disk(hwnd); return 0;
        case WM_DESTROY: wb_drop_frame(hwnd); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int disk_messages(void);

int32_t wb_disk_ui_run(const uint8_t* init_u8, size_t ilen, uint8_t preview_mode) {
    (void)preview_mode;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED);
    char init_d[512] = "C:\\";
    if (init_u8 && ilen > 0) { size_t n = ilen < 511 ? ilen : 511; memcpy(init_d, init_u8, n); init_d[n] = '\0'; }
    disk_rescan(init_d);

    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc; memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = disk_wnd_proc; wc.hInstance = hi;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)); wc.lpszClassName = L"WinBloodDiskClass";
    wb_class_icons(&wc);
    RegisterClassExW(&wc);

    HWND hw = CreateWindowExW(0, L"WinBloodDiskClass", L"WinBlood Disk",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 1100, 680, NULL, NULL, hi, NULL);
    if (!hw) return -1;
    BOOL dark = wb.dark; DwmSetWindowAttribute(hw, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    g_df_b = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_df_s = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

    disk_window=hw;
    return disk_messages();
}

int32_t wb_disk_show_clean(uint64_t count,uint64_t bytes) {
    WCHAR report[240];
    swprintf(report,240,L"%llu temporary files older than 24 hours   ·   %.1f MiB\n\nRead-only scan. No files were moved or deleted.",count,bytes/1048576.0);
    MessageBoxW(disk_window,report,L"WinBlood Cleaner",MB_OK|MB_ICONINFORMATION);
    return disk_messages();
}

static int disk_messages(void) {
    request_clean=0;
    MSG msg; while (!request_clean && GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    if(request_clean) return 2;
    if (g_df_b) DeleteObject(g_df_b); if (g_df_s) DeleteObject(g_df_s);
    return 0;
}
