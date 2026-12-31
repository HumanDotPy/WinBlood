#include "../../wb_native/c/theme.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _CRT_SECURE_NO_WARNINGS
#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup")
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "../../zrq_gov_core/c/probe_win32.h"
#include "tm_model.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif

#define ZRQ_TRAY_CLASS     L"ZrqGovTrayWndClassV2"
#define ZRQ_TM_CLASS       L"ZrqTaskManagerWndClassV2"
#define ZRQ_RUN_CLASS      L"ZrqRunTaskDlgClassV2"
#define WM_TRAY_ICON       (WM_APP + 1)
#define WM_TM_ACTIVATE     (WM_APP + 42)
#define ID_TM_REFRESH      3001
#define ID_TM_FILTER_EDIT  3002

#define IDM_HEADER         2000
#define IDM_OPEN_TM        2006
#define IDM_SHOW_REPORT    2001
#define IDM_OPEN_SEARCH    2002
#define IDM_OPEN_LOG       2003
#define IDM_TOGGLE_MUTE    2004
#define IDM_EXIT           2005

// Context menu & toolbar commands
#define IDC_ACT_EXPAND     4001
#define IDC_ACT_GRACEFUL   4002
#define IDC_ACT_END_PROC   4003
#define IDC_ACT_END_TREE   4004
#define IDC_ACT_OPEN_LOC   4005
#define IDC_ACT_PROPS      4006
#define IDC_ACT_INSPECT    4007
#define IDC_ACT_COPY_ROW   4008
#define IDC_ACT_COPY_PATH  4009
#define IDC_COL_GPU_MEM    4101
#define IDC_COL_COMMIT     4102
#define IDC_COL_THR_HND    4103
#define IDC_COL_PROC_IO    4104
#define IDC_COL_TCP_CONN   4105

#define HIST_LEN           120
#define MAX_FLIGHT_LINES   256
#define MAX_INV_ROWS       768
#define ICON_CACHE_CAP     256

typedef struct {
    char col0[96];
    char col1[192];
    char col2[24];
    char col3[24];
    char col4[260];
} InvRow;

typedef struct {
    char  exe_path[260];
    HICON hicon;
    int   used;
} IconSlot;

typedef struct {
    RECT rc;
    int  id;
} HitBtn;

static HWND g_tray_hwnd = NULL;
static HWND g_tm_hwnd = NULL;
static HWND g_filter_edit = NULL;
static HANDLE g_mutex = NULL;
static NOTIFYICONDATAW g_nid;
static int g_has_tray = 1;
static HICON g_icons[3] = { NULL, NULL, NULL };
static HICON g_default_app_icon = NULL;
static IconSlot g_icon_cache[ICON_CACHE_CAP];
static int g_pending_event = 0; // 1=report, 2=search, 3=flightlog, 4=mute, 5=exit, 6=show_tm
static uint8_t g_muted = 0;
static WCHAR g_menu_header[128] = L"Task Manager [HEALTHY]";

// Lightweight Task Manager State (foreground-only refresh!)
static int g_tm_visible = 0;
static int skip_pause_gap;
static int g_tm_paused = 0;
static int process_menu_open;
static uint32_t g_tm_refresh_ms = 1000;
static int g_tab = 0; // 0=Processes, 1=Performance, 2=Services, 3=Startup, 4=Flight Recorder
static int g_inv_scroll = 0;
static int list_bottom, show_diagnostics;
static RECT diagnostic_toggle, tabs[5];
static HFONT tm_icons;
static int g_selected_disk = 0;
static char g_status_msg[320] = "";

static int g_dpi = 96;
static HFONT g_f_hdr = NULL, g_f_tot = NULL, g_f_ui = NULL, g_f_bold = NULL, g_f_num = NULL, g_f_small = NULL;
static HBRUSH g_br_bg = NULL, g_br_card = NULL, g_br_card2 = NULL, g_br_inp = NULL;
static HDC g_back_dc = NULL;
static HBITMAP g_back_bmp = NULL;
static int g_back_w = 0, g_back_h = 0;

// Decoupled Telemetry + ViewModel
static ZrqFullFrame g_frame;
static ZrqProcInfo g_procs[ZRQ_MAX_PROCS];
static int g_proc_cnt = 0;
static TmViewModel g_vm;

static uint16_t g_hist_cpu[HIST_LEN];
static uint16_t g_hist_mem[HIST_LEN];
static uint16_t g_hist_gpu[HIST_LEN];
static uint16_t g_hist_disk[HIST_LEN];
static int g_hist_head = 0;
static int g_hist_len = 0;

// Toolbar hit-test rects updated on paint
static HitBtn g_tb_btns[16];
static int g_tb_btn_cnt = 0;
static int g_list_y = 0;
static int g_row_h = 28;
static int g_hdr_top = 0;
static int g_hdr_h = 44;

// Lazy Read-Only Services & Startup Inventory
static InvRow g_svc_rows[MAX_INV_ROWS];
static int g_svc_cnt = 0;
static int g_svc_loaded = 0;
static InvRow g_start_rows[MAX_INV_ROWS];
static int g_start_cnt = 0;
static int g_start_loaded = 0;

// Bounded Flight Recorder Ring Display Lines
static char g_flight_lines[MAX_FLIGHT_LINES][320];
static int g_flight_head = 0;
static int g_flight_cnt = 0;

static inline int sc(int px) { return MulDiv(px, g_dpi, 96); }

static void lower_str(const char* src, char* dst, size_t cap) {
    size_t i = 0;
    for (; src[i] && i + 1 < cap; ++i) dst[i] = (src[i] >= 'A' && src[i] <= 'Z') ? (char)(src[i] + 32) : src[i];
    dst[i] = '\0';
}

static int ci_contains(const char* hay, const char* needle_lo) {
    if (!needle_lo || !needle_lo[0]) return 1;
    char hlo[320];
    lower_str(hay, hlo, sizeof(hlo));
    return strstr(hlo, needle_lo) != NULL;
}

// ============================================================================
// Cached Native Small Application Icons (Zero GDI Leaks, Destroyed on Shutdown)
// ============================================================================

static HICON get_cached_app_icon(const char* exe_path) {
    if (!g_default_app_icon) {
        g_default_app_icon = LoadIconW(NULL, MAKEINTRESOURCEW(32512)); // IDI_APPLICATION
    }
    if (!exe_path || !exe_path[0]) return g_default_app_icon;
    for (int i = 0; i < ICON_CACHE_CAP; ++i) {
        if (g_icon_cache[i].used && _stricmp(g_icon_cache[i].exe_path, exe_path) == 0) {
            return g_icon_cache[i].hicon ? g_icon_cache[i].hicon : g_default_app_icon;
        }
    }
    int slot = -1;
    for (int i = 0; i < ICON_CACHE_CAP; ++i) {
        if (!g_icon_cache[i].used) { slot = i; break; }
    }
    if (slot < 0) return g_default_app_icon;

    WCHAR wp[260];
    HICON hico = NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, exe_path, -1, wp, 259) > 0) {
        SHFILEINFOW sfi;
        memset(&sfi, 0, sizeof(sfi));
        if (SHGetFileInfoW(wp, 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_SMALLICON) && sfi.hIcon) {
            hico = sfi.hIcon;
        }
    }
    g_icon_cache[slot].used = 1;
    snprintf(g_icon_cache[slot].exe_path, sizeof(g_icon_cache[slot].exe_path), "%s", exe_path);
    g_icon_cache[slot].hicon = hico;
    return hico ? hico : g_default_app_icon;
}

static void free_icon_cache(void) {
    for (int i = 0; i < ICON_CACHE_CAP; ++i) {
        if (g_icon_cache[i].used && g_icon_cache[i].hicon) {
            DestroyIcon(g_icon_cache[i].hicon);
        }
        g_icon_cache[i].used = 0;
        g_icon_cache[i].hicon = NULL;
    }
}

static void recreate_tm_fonts(void) {
    if(tm_icons) DeleteObject(tm_icons);
    tm_icons=wb_symbols(sc(15));
    if (g_f_hdr) DeleteObject(g_f_hdr);
    if (g_f_tot) DeleteObject(g_f_tot);
    if (g_f_ui) DeleteObject(g_f_ui);
    if (g_f_bold) DeleteObject(g_f_bold);
    if (g_f_num) DeleteObject(g_f_num);
    if (g_f_small) DeleteObject(g_f_small);

    g_f_hdr   = CreateFontW(-sc(15), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_f_tot   = CreateFontW(-sc(18), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_f_ui    = CreateFontW(-sc(14), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_f_bold  = CreateFontW(-sc(14), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_f_num   = CreateFontW(-sc(14), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_f_small = CreateFontW(-sc(12), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (g_filter_edit) SendMessageW(g_filter_edit, WM_SETFONT, (WPARAM)g_f_ui, TRUE);
}

static HICON create_status_dot_icon(uint8_t r, uint8_t g, uint8_t b) {
    const int S = 16;
    BITMAPV5HEADER bi; memset(&bi, 0, sizeof(bi));
    bi.bV5Size = sizeof(bi); bi.bV5Width = S; bi.bV5Height = -S;
    bi.bV5Planes = 1; bi.bV5BitCount = 32; bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00; bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
    uint32_t* px = NULL;
    HDC hdc = GetDC(NULL);
    HBITMAP hColor = CreateDIBSection(hdc, (BITMAPINFO*)&bi, DIB_RGB_COLORS, (void**)&px, NULL, 0);
    ReleaseDC(NULL, hdc);
    if (!hColor || !px) return LoadIconW(NULL, MAKEINTRESOURCEW(32516));
    uint32_t ring = 0xE8000000u | ((uint32_t)GetRValue(wb.panel) << 16) | ((uint32_t)GetGValue(wb.panel) << 8) | (uint32_t)GetBValue(wb.panel);
    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            float dx = (float)x - 7.5f, dy = (float)y - 7.5f, d2 = dx * dx + dy * dy;
            uint32_t col = 0;
            if (d2 <= 30.25f) col = (0xFFu << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
            else if (d2 <= 49.0f) col = ring;
            px[y * S + x] = col;
        }
    }
    HBITMAP hMask = CreateBitmap(S, S, 1, 1, NULL);
    ICONINFO ii; memset(&ii, 0, sizeof(ii)); ii.fIcon = TRUE; ii.hbmColor = hColor; ii.hbmMask = hMask;
    HICON hico = CreateIconIndirect(&ii);
    DeleteObject(hColor); DeleteObject(hMask);
    return hico ? hico : LoadIconW(NULL, MAKEINTRESOURCEW(32516));
}

// ============================================================================
// Telemetry Sampling, Ancestry, Services/Startup Loaders, Clipboard & Export
// ============================================================================

static void build_ancestry_str(uint32_t pid, char* out, size_t cap) {
    out[0] = '\0';
    uint32_t cur = pid;
    for (int hop = 0; hop < 5 && cur > 0; ++hop) {
        int found = -1;
        for (int i = 0; i < g_proc_cnt; ++i) if (g_procs[i].pid == cur) { found = i; break; }
        if (found < 0) break;
        char seg[96];
        snprintf(seg, sizeof(seg), "%s%s(%u)", hop ? " <- " : "", g_procs[found].name, cur);
        strncat(out, seg, cap - strlen(out) - 1);
        uint32_t next = g_procs[found].ppid;
        if (next == cur) break;
        cur = next;
    }
}

static void load_services_lazy(void) {
    g_svc_cnt = 0;
    g_svc_loaded = 1;
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) return;
    DWORD need = 0, cnt = 0, resume = 0;
    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, NULL, 0, &need, &cnt, &resume, NULL);
    uint8_t* buf = (uint8_t*)malloc(need + 4096);
    if (buf && EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, buf, need + 4096, &need, &cnt, &resume, NULL)) {
        ENUM_SERVICE_STATUS_PROCESSW* arr = (ENUM_SERVICE_STATUS_PROCESSW*)buf;
        for (DWORD i = 0; i < cnt && g_svc_cnt < MAX_INV_ROWS; ++i) {
            InvRow* r = &g_svc_rows[g_svc_cnt++];
            memset(r, 0, sizeof(*r));
            WideCharToMultiByte(CP_UTF8, 0, arr[i].lpServiceName, -1, r->col0, sizeof(r->col0) - 1, NULL, NULL);
            WideCharToMultiByte(CP_UTF8, 0, arr[i].lpDisplayName, -1, r->col1, sizeof(r->col1) - 1, NULL, NULL);
            snprintf(r->col2, sizeof(r->col2), "%s", arr[i].ServiceStatusProcess.dwCurrentState == SERVICE_RUNNING ? "Running" : "Stopped");
            DWORD st = 3; char rp[256]; snprintf(rp, sizeof(rp), "SYSTEM\\CurrentControlSet\\Services\\%s", r->col0);
            HKEY hk = NULL;
            if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, rp, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
                DWORD sz = sizeof(st); RegQueryValueExA(hk, "Start", NULL, NULL, (LPBYTE)&st, &sz); RegCloseKey(hk);
            }
            snprintf(r->col3, sizeof(r->col3), "%s", st == 2 ? "Auto" : (st == 3 ? "Manual" : (st == 4 ? "Disabled" : "Sys")));
            snprintf(r->col4, sizeof(r->col4), "%u", (unsigned)arr[i].ServiceStatusProcess.dwProcessId);
        }
    }
    free(buf);
    CloseServiceHandle(scm);
}

static void load_startup_key(HKEY root, const char* sub, const char* src) {
    HKEY hk = NULL;
    if (RegOpenKeyExA(root, sub, 0, KEY_READ, &hk) != ERROR_SUCCESS) return;
    for (DWORD i = 0; g_start_cnt < MAX_INV_ROWS; ++i) {
        char vn[96], vd[260]; DWORD vnl = sizeof(vn) - 1, vdl = sizeof(vd) - 1, ty = 0;
        if (RegEnumValueA(hk, i, vn, &vnl, NULL, &ty, (LPBYTE)vd, &vdl) != ERROR_SUCCESS) break;
        if (ty != REG_SZ && ty != REG_EXPAND_SZ) continue;
        vn[vnl] = '\0'; vd[vdl] = '\0';
        InvRow* r = &g_start_rows[g_start_cnt++];
        memset(r, 0, sizeof(*r));
        snprintf(r->col0, sizeof(r->col0), "%s", vn);
        snprintf(r->col1, sizeof(r->col1), "%s", src);
        snprintf(r->col4, sizeof(r->col4), "%s", vd);
    }
    RegCloseKey(hk);
}

#include <shlobj.h>
static void startup_folder(int id,const char *source) {
    WCHAR folder[MAX_PATH],pattern[MAX_PATH+4];
    if(FAILED(SHGetFolderPathW(NULL,id,NULL,0,folder))) return;
    swprintf(pattern,ARRAYSIZE(pattern),L"%ls\\*",folder);
    WIN32_FIND_DATAW fd;
    HANDLE search=FindFirstFileW(pattern,&fd);
    if(search==INVALID_HANDLE_VALUE) return;
    do {
        if(g_start_cnt==MAX_INV_ROWS) break;
        if((fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||!_wcsicmp(fd.cFileName,L"desktop.ini")) continue;
        InvRow *item=&g_start_rows[g_start_cnt++];
        ZeroMemory(item,sizeof(*item));
        if(!WideCharToMultiByte(CP_UTF8,0,fd.cFileName,-1,item->col0,sizeof(item->col0),NULL,NULL))
            strcpy(item->col0,"Long filename");
        strcpy(item->col1,source);
        WideCharToMultiByte(CP_UTF8,0,folder,-1,item->col4,sizeof(item->col4),NULL,NULL);
    } while(FindNextFileW(search,&fd));
    FindClose(search);
}

static void load_startup_lazy(void) {
    g_start_cnt = 0;
    g_start_loaded = 1;
    startup_folder(CSIDL_STARTUP,"User startup");
    startup_folder(CSIDL_COMMON_STARTUP,"All users");
    load_startup_key(HKEY_CURRENT_USER,"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce","HKCU\\RunOnce");
    load_startup_key(HKEY_LOCAL_MACHINE,"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce","HKLM\\RunOnce");
    load_startup_key(HKEY_CURRENT_USER,  "Software\\Microsoft\\Windows\\CurrentVersion\\Run", "HKCU\\Run");
    load_startup_key(HKEY_LOCAL_MACHINE, "Software\\Microsoft\\Windows\\CurrentVersion\\Run", "HKLM\\Run");
    load_startup_key(HKEY_LOCAL_MACHINE, "Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run", "HKLM\\Run32");
    load_services_lazy();
    for(int i=0;i<g_svc_cnt&&g_start_cnt<MAX_INV_ROWS;i++) {
        const InvRow *svc=&g_svc_rows[i];
        if(strcmp(svc->col3,"Auto")) continue;
        InvRow *item=&g_start_rows[g_start_cnt++];
        ZeroMemory(item,sizeof(*item));
        strcpy(item->col0,svc->col0);
        strcpy(item->col1,"Auto service");
        snprintf(item->col4,sizeof(item->col4),"%s  ·  %s",svc->col2,svc->col1);
    }
}

// Keep the public service name with the process identity. Only refresh SCM
// metadata for the visible process view and never open individual services.
static void service_names(void) {
    static struct { DWORD pid;uint64_t created;char label[80]; } cache[512];
    static int used;
    static ULONGLONG next;
    if(!g_tm_visible) return;
    if(GetTickCount64()>=next) {
        next=GetTickCount64()+30000;
        used=0;
        SC_HANDLE scm=OpenSCManagerW(NULL,NULL,SC_MANAGER_ENUMERATE_SERVICE);
        if(!scm) return;
        DWORD need=0,count=0,resume=0;
        BYTE *buf=malloc(256*1024);
        if(buf&&EnumServicesStatusExW(scm,SC_ENUM_PROCESS_INFO,SERVICE_WIN32,SERVICE_ACTIVE,buf,256*1024,&need,&count,&resume,NULL)) {
            ENUM_SERVICE_STATUS_PROCESSW *rows=(void*)buf;
            for(DWORD i=0;i<count;i++) {
                DWORD pid=rows[i].ServiceStatusProcess.dwProcessId;
                if(!pid) continue;
                int j=0;
                while(j<g_proc_cnt&&g_procs[j].pid!=pid) j++;
                if(j==g_proc_cnt||_stricmp(g_procs[j].name,"svchost.exe")) continue;
                int k=0;
                while(k<used&&cache[k].pid!=pid) k++;
                if(k==ARRAYSIZE(cache)) continue;
                if(k==used) {
                    cache[k].pid=pid;cache[k].created=g_procs[j].create_time;
                    cache[k].label[0]=0;used++;
                }
                char label[80];
                if(!WideCharToMultiByte(CP_UTF8,0,rows[i].lpServiceName,-1,label,80,NULL,NULL)) continue;
                size_t len=strlen(cache[k].label);
                if(len+strlen(label)+3<=80) snprintf(cache[k].label+len,80-len,"%s%s",len?", ":"",label);
            }
        }
        free(buf);
        CloseServiceHandle(scm);
    }
    for(int j=0;j<g_proc_cnt;j++) if(!_stricmp(g_procs[j].name,"svchost.exe"))
        for(int k=0;k<used;k++) if(cache[k].pid==g_procs[j].pid&&cache[k].created==g_procs[j].create_time) {
            snprintf(g_procs[j].services,sizeof(g_procs[j].services),"%s",cache[k].label);break;
        }
}

static void tm_sample_now(void) {
    zrq_probe_capture_full_ex(&g_frame, g_procs, ZRQ_MAX_PROCS, ZRQ_CAP_ALL);
    g_proc_cnt = (int)g_frame.proc_count_actual;

    service_names();
    uint16_t cpu_v = (uint16_t)(g_frame.cpu_total_permille > 1000 ? 1000 : g_frame.cpu_total_permille);
    uint64_t ram_u = g_frame.sys.ram_total_mb >= g_frame.sys.ram_avail_mb ? (g_frame.sys.ram_total_mb - g_frame.sys.ram_avail_mb) : 0;
    uint16_t mem_v = (uint16_t)(g_frame.sys.ram_total_mb > 0 ? (ram_u * 1000ULL) / g_frame.sys.ram_total_mb : 0);
    uint16_t gpu_v = (g_frame.gpu_pdh_state == ZRQ_GPU_STATE_OK)
        ? (uint16_t)(g_frame.gpu_wddm_permille > 1000 ? 1000 : g_frame.gpu_wddm_permille)
        : (uint16_t)(g_frame.sys.gpu_util_pct * 10ULL);
    uint16_t dsk_v = (uint16_t)(g_frame.disk_active_permille > 1000 ? 1000 : g_frame.disk_active_permille);

    g_hist_cpu[g_hist_head] = cpu_v;
    g_hist_mem[g_hist_head] = mem_v;
    g_hist_gpu[g_hist_head] = gpu_v;
    g_hist_disk[g_hist_head] = dsk_v;
    g_hist_head = (g_hist_head + 1) % HIST_LEN;
    if (g_hist_len < HIST_LEN) g_hist_len++;

    tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt);
}

static void copy_str_clip(HWND hwnd, const char* txt) {
    int wn = MultiByteToWideChar(CP_UTF8, 0, txt, -1, NULL, 0);
    if (wn <= 0) return;
    HGLOBAL hm = GlobalAlloc(GMEM_MOVEABLE, (size_t)wn * sizeof(WCHAR));
    if (!hm) return;
    WCHAR* p = (WCHAR*)GlobalLock(hm);
    if (p) {
        MultiByteToWideChar(CP_UTF8, 0, txt, -1, p, wn);
        GlobalUnlock(hm);
        if (OpenClipboard(hwnd)) { EmptyClipboard(); SetClipboardData(CF_UNICODETEXT, hm); CloseClipboard(); return; }
    }
    GlobalFree(hm);
}

static void export_snapshot_csv(void) {
    char loc[384] = ".";
    GetEnvironmentVariableA("LOCALAPPDATA", loc, sizeof(loc));
    char dir[460]; snprintf(dir, sizeof(dir), "%s\\ZeroRequiem\\exports", loc);
    CreateDirectoryA(dir, NULL);
    char path[512];
    snprintf(path, sizeof(path), "%s\\zrq-tm-%llu.csv", dir, (unsigned long long)GetTickCount64());
    FILE* fp = fopen(path, "wb");
    if (!fp) return;
    fprintf(fp, "PID,PPID,AppName,ExeName,CPU_Pct,PrivWS_MiB,PrivCommit_MiB,TotalWS_MiB,PhysDisk_Read_Bps,PhysDisk_Write_Bps,PhysDisk_Paging_Bps,ProcIO_Read_KBs,ProcIO_Write_KBs,NetExt_Tx_Bps,NetExt_Rx_Bps,NetLoopback_Bps,TCP_Conns,GPU_WDDM_Pct,GPU_Engine,GPU_Ded_MiB,GPU_Shr_MiB,Threads,Handles,ExePath\n");
    for (int i = 0; i < g_proc_cnt; ++i) {
        const ZrqProcInfo* p = &g_procs[i];
        fprintf(fp, "%u,%u,\"%s\",\"%s\",%.1f,%.1f,%.1f,%.1f,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%u,%.1f,\"%s\",%.1f,%.1f,%u,%u,\"%s\"\n",
            p->pid, p->ppid, p->app_name, p->name, (double)p->cpu_permille / 10.0,
            (double)p->priv_ws_bytes / (1024.0 * 1024.0), (double)p->priv_bytes / (1024.0 * 1024.0),
            (double)p->ws_bytes / (1024.0 * 1024.0),
            (unsigned long long)p->disk_r_bps, (unsigned long long)p->disk_w_bps, (unsigned long long)p->disk_paging_bps,
            (unsigned long long)p->io_read_kbs, (unsigned long long)p->io_write_kbs,
            (unsigned long long)p->net_tx_bps, (unsigned long long)p->net_rx_bps, (unsigned long long)p->net_lo_bps,
            p->tcp_conns, (double)p->gpu_util_permille / 10.0, p->gpu_eng_name,
            (double)p->gpu_vram_bytes / (1024.0 * 1024.0), (double)p->gpu_shared_bytes / (1024.0 * 1024.0),
            p->threads, p->handles, p->exe_path);
    }
    fclose(fp);
    snprintf(g_status_msg, sizeof(g_status_msg), "Exported %d processes to %s", g_proc_cnt, path);
    InvalidateRect(g_tm_hwnd, NULL, FALSE);
}

// ============================================================================
// Safe User-Initiated Actions: Run New Task, End Task, End Process, End Tree,
// Open File Location, File Properties, Copy (Strict PID + CreateTime Verified!)
// ============================================================================

static WCHAR g_run_cmd_buf[512] = L"";
static int g_run_ok = 0;
static HWND g_run_edit = NULL;

static LRESULT CALLBACK run_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_COMMAND:
            if (LOWORD(wp) == IDOK) {
                GetWindowTextW(g_run_edit, g_run_cmd_buf, 511);
                g_run_ok = 1;
                DestroyWindow(hwnd);
                return 0;
            }
            if (LOWORD(wp) == IDCANCEL) {
                g_run_ok = 0;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        case WM_CLOSE:
            g_run_ok = 0;
            DestroyWindow(hwnd);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void show_run_new_task_dialog(HWND owner) {
    HINSTANCE hi = GetModuleHandleW(NULL);
    static int reg = 0;
    if (!reg) {
        WNDCLASSEXW wc; memset(&wc, 0, sizeof(wc));
        wc.cbSize = sizeof(wc); wc.lpfnWndProc = run_dlg_proc; wc.hInstance = hi;
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = ZRQ_RUN_CLASS;
        RegisterClassExW(&wc);
        reg = 1;
    }
    g_run_ok = 0;
    g_run_cmd_buf[0] = L'\0';
    RECT pr; GetWindowRect(owner, &pr);
    int dw = sc(440), dh = sc(155);
    int dx = pr.left + (pr.right - pr.left - dw) / 2;
    int dy = pr.top + (pr.bottom - pr.top - dh) / 2;

    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, ZRQ_RUN_CLASS, L"Run new task (standard user)",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, dx, dy, dw, dh, owner, NULL, hi, NULL);
    if (!dlg) return;

    HWND lbl = CreateWindowExW(0, L"STATIC", L"Type the name of a program, folder, document, or command to open:",
        WS_CHILD | WS_VISIBLE, sc(14), sc(14), dw - sc(34), sc(20), dlg, NULL, hi, NULL);
    g_run_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
        sc(14), sc(40), dw - sc(34), sc(26), dlg, (HMENU)100, hi, NULL);
    HWND bok = CreateWindowExW(0, L"BUTTON", L"Run", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP,
        dw - sc(188), sc(80), sc(80), sc(28), dlg, (HMENU)IDOK, hi, NULL);
    HWND bca = CreateWindowExW(0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        dw - sc(100), sc(80), sc(80), sc(28), dlg, (HMENU)IDCANCEL, hi, NULL);
    SendMessageW(lbl, WM_SETFONT, (WPARAM)g_f_ui, TRUE);
    SendMessageW(g_run_edit, WM_SETFONT, (WPARAM)g_f_ui, TRUE);
    SendMessageW(bok, WM_SETFONT, (WPARAM)g_f_ui, TRUE);
    SendMessageW(bca, WM_SETFONT, (WPARAM)g_f_ui, TRUE);
    SetFocus(g_run_edit);

    EnableWindow(owner, FALSE);
    MSG msg;
    while (IsWindow(dlg) && GetMessageW(&msg, NULL, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) {
            SendMessageW(dlg, WM_COMMAND, IDOK, 0); continue;
        }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0); continue;
        }
        if (!IsDialogMessageW(dlg, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);

    if (g_run_ok && g_run_cmd_buf[0]) {
        // Parse command + optional parameters cleanly; launch strictly non-elevated via ShellExecuteW("open")!
        WCHAR file[512] = L"", params[512] = L"";
        const WCHAR* s = g_run_cmd_buf;
        while (*s == L' ') s++;
        if (*s == L'"') {
            s++;
            const WCHAR* e = wcschr(s, L'"');
            if (e) {
                size_t n = (size_t)(e - s); if (n > 511) n = 511;
                wcsncpy(file, s, n); file[n] = L'\0';
                s = e + 1; while (*s == L' ') s++;
                wcsncpy(params, s, 511);
            } else wcsncpy(file, s, 511);
        } else {
            const WCHAR* sp = wcschr(s, L' ');
            if (sp) {
                size_t n = (size_t)(sp - s); if (n > 511) n = 511;
                wcsncpy(file, s, n); file[n] = L'\0';
                while (*sp == L' ') sp++;
                wcsncpy(params, sp, 511);
            } else wcsncpy(file, s, 511);
        }
        HINSTANCE r = ShellExecuteW(owner, L"open", file, params[0] ? params : NULL, NULL, SW_SHOWNORMAL);
        if ((intptr_t)r <= 32) {
            MessageBoxW(owner, L"Windows could not start that command. Check the path or permissions.", L"Run new task", MB_OK | MB_ICONWARNING);
        } else {
            snprintf(g_status_msg, sizeof(g_status_msg), "Launched new task (standard user)");
        }
    }
}

static const char* action_rc_text(int32_t rc) {
    switch (rc) {
        case ZRQ_ACT_OK:             return "completed";
        case ZRQ_ACT_PROTECTED:      return "protected system process (cannot be ended)";
        case ZRQ_ACT_STALE_IDENTITY: return "process identity changed (stale PID rejected safely)";
        case ZRQ_ACT_ACCESS_DENIED:  return "access denied (elevated or protected; Task Manager runs non-elevated)";
        case ZRQ_ACT_EXITED:         return "process already exited";
        case ZRQ_ACT_NO_WINDOW:      return "no visible window to close gracefully (use Force End Process)";
        default:                     return "operation failed";
    }
}

static void open_file_location_utf8(HWND owner, const char* exe_path) {
    if (!exe_path || !exe_path[0]) {
        snprintf(g_status_msg, sizeof(g_status_msg), "Executable path unavailable (system or protected process)");
        InvalidateRect(owner, NULL, FALSE);
        return;
    }
    WCHAR wp[320], arg[360];
    MultiByteToWideChar(CP_UTF8, 0, exe_path, -1, wp, 319);
    _snwprintf(arg, 359, L"/select,\"%ls\"", wp);
    ShellExecuteW(owner, L"open", L"explorer.exe", arg, NULL, SW_SHOWNORMAL);
}

static void open_file_props_utf8(HWND owner, const char* exe_path) {
    if (!exe_path || !exe_path[0]) {
        snprintf(g_status_msg, sizeof(g_status_msg), "File properties unavailable (system or protected process)");
        InvalidateRect(owner, NULL, FALSE);
        return;
    }
    WCHAR wp[320];
    MultiByteToWideChar(CP_UTF8, 0, exe_path, -1, wp, 319);
    SHELLEXECUTEINFOW sei; memset(&sei, 0, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST;
    sei.hwnd = owner;
    sei.lpVerb = L"properties";
    sei.lpFile = wp;
    sei.nShow = SW_SHOW;
    ShellExecuteExW(&sei);
}

static void exec_process_action(HWND owner, int cmd) {
    if (g_tab != 0 || g_vm.selected_row < 0 || g_vm.selected_row >= g_vm.row_count) return;
    const TmViewRow* r = &g_vm.rows[g_vm.selected_row];
    if (r->kind == TM_ROW_SECTION) return;

    int is_multi_group = (r->kind == TM_ROW_GROUP && g_vm.groups[r->group_idx].child_count > 1);
    const TmAppGroup* gr = (r->kind == TM_ROW_GROUP || r->kind == TM_ROW_CHILD) ? &g_vm.groups[r->group_idx] : NULL;
    const ZrqProcInfo* p = (r->proc_idx >= 0 && r->proc_idx < g_proc_cnt) ? &g_procs[r->proc_idx] : NULL;

    if (cmd == IDC_ACT_EXPAND && r->kind == TM_ROW_GROUP) {
        tm_model_toggle_expand(&g_vm, g_vm.selected_row);
        tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt);
        InvalidateRect(owner, NULL, FALSE);
        return;
    }
    if (cmd == IDC_ACT_OPEN_LOC) {
        open_file_location_utf8(owner, is_multi_group && gr ? gr->exe_path : (p ? p->exe_path : ""));
        return;
    }
    if (cmd == IDC_ACT_PROPS) {
        open_file_props_utf8(owner, is_multi_group && gr ? gr->exe_path : (p ? p->exe_path : ""));
        return;
    }
    if (cmd == IDC_ACT_INSPECT) {
        const char* fstr = (is_multi_group && gr) ? gr->display_name : (p ? p->name : "");
        g_vm.view_mode = TM_VIEW_DETAILS;
        snprintf(g_vm.filter, sizeof(g_vm.filter), "%s", fstr);
        if (g_filter_edit) {
            WCHAR wf[128]; MultiByteToWideChar(CP_UTF8, 0, g_vm.filter, -1, wf, 127);
            SetWindowTextW(g_filter_edit, wf);
        }
        tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt);
        InvalidateRect(owner, NULL, FALSE);
        return;
    }
    if (cmd == IDC_ACT_COPY_PATH) {
        const char* ep = (is_multi_group && gr) ? gr->exe_path : (p ? p->exe_path : "");
        if (ep[0]) { copy_str_clip(owner, ep); snprintf(g_status_msg, sizeof(g_status_msg), "Copied path: %s", ep); }
        else snprintf(g_status_msg, sizeof(g_status_msg), "No executable path available to copy");
        InvalidateRect(owner, NULL, FALSE);
        return;
    }
    if (cmd == IDC_ACT_COPY_ROW) {
        char out[640], m1[24], m2[24], ds[24], ns[24];
        if (is_multi_group && gr) {
            tm_fmt_bytes(gr->mem_priv_ws, m1, sizeof(m1));
            tm_fmt_bytes(gr->mem_commit, m2, sizeof(m2));
            tm_fmt_bps_mbs(gr->disk_r_bps + gr->disk_w_bps, ds, sizeof(ds));
            tm_fmt_bps_mbps(gr->net_tx_bps + gr->net_rx_bps, ns, sizeof(ns));
            snprintf(out, sizeof(out), "%s (%u procs) | CPU %u.%u%% | Mem(PrivWS) %s | Commit %s | PhysDisk %s | NetExt %s | GPU %u.%u%% | Exe: %s",
                gr->display_name, gr->child_count, gr->cpu_permille / 10, gr->cpu_permille % 10, m1, m2, ds, ns,
                gr->gpu_util_permille / 10, gr->gpu_util_permille % 10, gr->exe_path);
        } else if (p) {
            char anc[220]; build_ancestry_str(p->pid, anc, sizeof(anc));
            tm_fmt_bytes(p->priv_ws_bytes, m1, sizeof(m1));
            tm_fmt_bytes(p->priv_bytes, m2, sizeof(m2));
            tm_fmt_bps_mbs(p->disk_r_bps + p->disk_w_bps, ds, sizeof(ds));
            tm_fmt_bps_mbps(p->net_tx_bps + p->net_rx_bps, ns, sizeof(ns));
            snprintf(out, sizeof(out), "%s [%s PID %u] | CPU %u.%u%% | Mem(PrivWS) %s | Commit %s | PhysDisk %s | NetExt %s | GPU %u.%u%% (%s) | %s",
                p->app_name, p->name, p->pid, p->cpu_permille / 10, p->cpu_permille % 10, m1, m2, ds, ns,
                p->gpu_util_permille / 10, p->gpu_util_permille % 10, p->gpu_eng_name, anc);
        } else return;
        copy_str_clip(owner, out);
        snprintf(g_status_msg, sizeof(g_status_msg), "Copied selection summary to clipboard");
        InvalidateRect(owner, NULL, FALSE);
        return;
    }

    // Destructive / Close actions: snapshot exact (PID, CreateTime) pairs BEFORE any modal dialog!
    if (is_multi_group && gr) {
        typedef struct { uint32_t pid; uint64_t ctime; } TargetPair;
        TargetPair targets[256];
        uint32_t nt = 0;
        for (uint32_t c = 0; c < gr->child_count && nt < 256; ++c) {
            const ZrqProcInfo* cp = &g_procs[g_vm.group_children[gr->first_child_idx + c]];
            targets[nt].pid = cp->pid;
            targets[nt].ctime = cp->create_time;
            nt++;
        }
        char app_title[96]; snprintf(app_title, sizeof(app_title), "%s", gr->display_name);

        if (cmd == IDC_ACT_GRACEFUL) {
            uint32_t sent = 0, denied = 0;
            for (uint32_t i = 0; i < nt; ++i) {
                int32_t rc = zrq_proc_graceful_close(targets[i].pid, targets[i].ctime);
                if (rc == ZRQ_ACT_OK) sent++;
                else if (rc == ZRQ_ACT_ACCESS_DENIED || rc == ZRQ_ACT_PROTECTED) denied++;
            }
            if (sent > 0) snprintf(g_status_msg, sizeof(g_status_msg), "Sent graceful close to %u window(s) of %s", sent, app_title);
            else snprintf(g_status_msg, sizeof(g_status_msg), "No closeable window for %s (%u protected/denied) — use Force End App if needed", app_title, denied);
            InvalidateRect(owner, NULL, FALSE);
            return;
        }
        if (cmd == IDC_ACT_END_PROC || cmd == IDC_ACT_END_TREE) {
            WCHAR wmsg[512], wapp[96];
            MultiByteToWideChar(CP_UTF8, 0, app_title, -1, wapp, 95);
            _snwprintf(wmsg, 511,
                L"Force end ALL %u processes belonging to \"%ls\"?\n\nUnsaved work in this application will be lost.\nEach process identity (PID + creation time) is re-verified before termination.",
                nt, wapp);
            if (MessageBoxW(owner, wmsg, L"Confirm End App", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
            uint32_t killed = 0, denied = 0, stale = 0;
            for (uint32_t i = 0; i < nt; ++i) {
                uint32_t werr = 0;
                int32_t rc = zrq_proc_terminate(targets[i].pid, targets[i].ctime, &werr);
                if (rc == ZRQ_ACT_OK) killed++;
                else if (rc == ZRQ_ACT_STALE_IDENTITY) stale++;
                else if (rc == ZRQ_ACT_ACCESS_DENIED || rc == ZRQ_ACT_PROTECTED) denied++;
            }
            snprintf(g_status_msg, sizeof(g_status_msg), "End app %s: %u ended, %u access denied/protected, %u stale skipped", app_title, killed, denied, stale);
            if (killed == 0 && denied > 0) {
                MessageBoxW(owner, L"Access denied: this application is protected or elevated.\nTask Manager runs non-elevated by default.", L"Cannot End App", MB_OK | MB_ICONINFORMATION);
            }
            tm_sample_now();
            InvalidateRect(owner, NULL, FALSE);
            return;
        }
    } else if (p) {
        uint32_t pid = p->pid;
        uint64_t ctime = p->create_time;
        char app_title[96], raw_exe[64];
        snprintf(app_title, sizeof(app_title), "%s", p->app_name[0] ? p->app_name : p->name);
        snprintf(raw_exe, sizeof(raw_exe), "%s", p->name);

        if (cmd == IDC_ACT_GRACEFUL) {
            int32_t rc = zrq_proc_graceful_close(pid, ctime);
            snprintf(g_status_msg, sizeof(g_status_msg), "Graceful close %s (PID %u): %s", app_title, pid, action_rc_text(rc));
            InvalidateRect(owner, NULL, FALSE);
            return;
        }
        if (cmd == IDC_ACT_END_PROC || cmd == IDC_ACT_END_TREE) {
            if (pid <= 4 || (p->proc_flags & ZRQ_PFLAG_PROTECTED)) {
                snprintf(g_status_msg, sizeof(g_status_msg), "Cannot end %s (PID %u): protected or requires Administrator privileges", app_title, pid);
                WCHAR wmsg[384], wapp[96];
                MultiByteToWideChar(CP_UTF8, 0, app_title, -1, wapp, 95);
                _snwprintf(wmsg, 383, L"Access denied: \"%ls\" (PID %u) is protected or requires Administrator privileges.\n\nTask Manager runs non-elevated by default.", wapp, pid);
                MessageBoxW(owner, wmsg, L"Permission Required", MB_OK | MB_ICONINFORMATION);
                InvalidateRect(owner, NULL, FALSE);
                return;
            }
            WCHAR wmsg[512], wapp[96], wexe[64];
            MultiByteToWideChar(CP_UTF8, 0, app_title, -1, wapp, 95);
            MultiByteToWideChar(CP_UTF8, 0, raw_exe, -1, wexe, 63);
            _snwprintf(wmsg, 511,
                cmd == IDC_ACT_END_TREE
                    ? L"Force end \"%ls\" (%ls, PID %u) AND all descendant child processes?\n\nUnsaved work will be lost. PID + creation time is verified on each open handle."
                    : L"Force end \"%ls\" (%ls, PID %u)?\n\nUnsaved work will be lost. PID + creation time is verified on the open handle.",
                wapp, wexe, pid);
            if (MessageBoxW(owner, wmsg, cmd == IDC_ACT_END_TREE ? L"Confirm End Process Tree" : L"Confirm End Process", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;

            if (cmd == IDC_ACT_END_TREE) {
                uint32_t killed = 0, denied = 0;
                int32_t rc = zrq_proc_terminate_tree(pid, ctime, &killed, &denied);
                snprintf(g_status_msg, sizeof(g_status_msg), "End tree %s (PID %u): %u ended, %u denied (%s)", app_title, pid, killed, denied, action_rc_text(rc));
            } else {
                uint32_t werr = 0;
                int32_t rc = zrq_proc_terminate(pid, ctime, &werr);
                snprintf(g_status_msg, sizeof(g_status_msg), "End process %s (PID %u): %s", app_title, pid, action_rc_text(rc));
                if (rc == ZRQ_ACT_ACCESS_DENIED || rc == ZRQ_ACT_PROTECTED) {
                    MessageBoxW(owner, L"Access denied: this process is protected or elevated.", L"Cannot End Process", MB_OK | MB_ICONINFORMATION);
                }
            }
            tm_sample_now();
            InvalidateRect(owner, NULL, FALSE);
        }
    }
}

static void show_process_context_menu(HWND hwnd, POINT screen_pt) {
    if (g_tab != 0 || g_vm.selected_row < 0 || g_vm.selected_row >= g_vm.row_count) return;
    const TmViewRow* r = &g_vm.rows[g_vm.selected_row];
    if (r->kind == TM_ROW_SECTION) return;

    HMENU hm = CreatePopupMenu();
    if (!hm) return;

    int is_multi = (r->kind == TM_ROW_GROUP && g_vm.groups[r->group_idx].child_count > 1);
    const TmAppGroup* gr = (r->kind == TM_ROW_GROUP || r->kind == TM_ROW_CHILD) ? &g_vm.groups[r->group_idx] : NULL;
    const ZrqProcInfo* p = (r->proc_idx >= 0 && r->proc_idx < g_proc_cnt) ? &g_procs[r->proc_idx] : NULL;
    int is_prot = is_multi && gr ? ((gr->flags & ZRQ_PFLAG_PROTECTED) != 0) : (p ? ((p->proc_flags & ZRQ_PFLAG_PROTECTED) != 0 || p->pid <= 4) : 1);
    int has_exe = is_multi && gr ? (gr->exe_path[0] != '\0') : (p && p->exe_path[0] != '\0');

    if (is_multi && gr) {
        WCHAR lbl[128];
        _snwprintf(lbl, 127, gr->is_expanded ? L"Collapse group (%u processes)" : L"Expand group (%u processes)", gr->child_count);
        AppendMenuW(hm, MF_STRING, IDC_ACT_EXPAND, lbl);
        AppendMenuW(hm, MF_SEPARATOR, 0, NULL);
        _snwprintf(lbl, 127, L"End app (Graceful close — %u processes)", gr->child_count);
        AppendMenuW(hm, MF_STRING | (is_prot ? MF_GRAYED : 0), IDC_ACT_GRACEFUL, lbl);
        _snwprintf(lbl, 127, is_prot ? L"Force end app (Protected / Admin required)" : L"End task (%u processes)...\tDel", gr->child_count);
        AppendMenuW(hm, MF_STRING | (is_prot ? MF_GRAYED : 0), IDC_ACT_END_PROC, lbl);
    } else if (p) {
        AppendMenuW(hm, MF_STRING | (is_prot ? MF_GRAYED : 0), IDC_ACT_GRACEFUL, L"Close window gracefully");
        AppendMenuW(hm, MF_STRING | (is_prot ? MF_GRAYED : 0), IDC_ACT_END_PROC,
            is_prot ? L"End process (Protected / Admin required)" : L"End task...\tDel");
        AppendMenuW(hm, MF_STRING | (is_prot ? MF_GRAYED : 0), IDC_ACT_END_TREE,
            is_prot ? L"End process tree (Protected)" : L"End process tree...");
    }
    AppendMenuW(hm, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hm, MF_STRING | (has_exe ? 0 : MF_GRAYED), IDC_ACT_OPEN_LOC, L"Open file location");
    AppendMenuW(hm, MF_STRING | (has_exe ? 0 : MF_GRAYED), IDC_ACT_PROPS,    L"File properties");
    AppendMenuW(hm, MF_STRING, IDC_ACT_INSPECT, L"Inspect in Details view");
    AppendMenuW(hm, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hm, MF_STRING, IDC_ACT_COPY_ROW, L"Copy summary\tCtrl+C");
    AppendMenuW(hm, MF_STRING | (has_exe ? 0 : MF_GRAYED), IDC_ACT_COPY_PATH, L"Copy executable path");

    // TrackPopupMenu pumps timer messages. Keep the displayed identities stable until dispatch.
    process_menu_open=1;
    UINT cmd = TrackPopupMenu(hm, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen_pt.x, screen_pt.y, 0, hwnd, NULL);
    DestroyMenu(hm);
    process_menu_open=0;
    if (cmd) exec_process_action(hwnd, (int)cmd);
}

static void show_columns_menu(HWND hwnd, POINT pt) {
    HMENU hm = CreatePopupMenu();
    if (!hm) return;
    AppendMenuW(hm, MF_STRING | (g_vm.show_gpu_mem_col ? MF_CHECKED : 0),  IDC_COL_GPU_MEM,  L"Show GPU Memory (Dedicated VRAM)");
    AppendMenuW(hm, MF_STRING | (g_vm.show_commit_col ? MF_CHECKED : 0),   IDC_COL_COMMIT,   L"Show Private Commit");
    AppendMenuW(hm, MF_STRING | (g_vm.show_proc_io_col ? MF_CHECKED : 0),  IDC_COL_PROC_IO,  L"Show Proc I/O (incl. cache/pipes/net)");
    AppendMenuW(hm, MF_STRING | (g_vm.show_tcp_conn_col ? MF_CHECKED : 0), IDC_COL_TCP_CONN, L"Show TCP Connections");
    AppendMenuW(hm, MF_STRING | (g_vm.show_thr_hnd_cols ? MF_CHECKED : 0), IDC_COL_THR_HND,  L"Show Threads & Handles");
    UINT cmd = TrackPopupMenu(hm, TPM_RETURNCMD, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(hm);
    if (cmd == IDC_COL_GPU_MEM) g_vm.show_gpu_mem_col = !g_vm.show_gpu_mem_col;
    else if (cmd == IDC_COL_COMMIT) g_vm.show_commit_col = !g_vm.show_commit_col;
    else if (cmd == IDC_COL_PROC_IO) g_vm.show_proc_io_col = !g_vm.show_proc_io_col;
    else if (cmd == IDC_COL_TCP_CONN) g_vm.show_tcp_conn_col = !g_vm.show_tcp_conn_col;
    else if (cmd == IDC_COL_THR_HND) g_vm.show_thr_hnd_cols = !g_vm.show_thr_hnd_cols;
    else return;
    InvalidateRect(hwnd, NULL, FALSE);
}

// Explicit user-controlled ephemeral UAC helper launcher (ONLY used when direct non-elevated ETW returns ACCESS_DENIED!)
static void launch_uac_etw_helper(HWND owner) {
    int yn = MessageBoxW(owner,
        L"Direct non-elevated ETW was denied on this account (not in Performance Log Users).\n\n"
        L"Start a temporary, metadata-only Disk & Network ETW collector helper (zrq-gov.exe etw-helper)?\n"
        L"• Scope: Physical disk R/W bytes & TCP/UDP byte totals per PID ONLY\n"
        L"• Zero payloads, zero file paths, zero IP retention, zero disk traces\n"
        L"• Automatically stops & exits when Task Manager hides or closes (not installed as a service).",
        L"Enable Live Physical Disk & Network Telemetry (ETW)", MB_YESNO | MB_ICONINFORMATION);
    if (yn != IDYES) return;

    char sid[128] = "";
    if (zrq_probe_current_user_sid(sid, sizeof(sid)) != 0 || !sid[0]) {
        snprintf(g_status_msg, sizeof(g_status_msg), "Could not resolve current user SID for protected helper pipe");
        return;
    }
    WCHAR exe_dir[MAX_PATH] = L"";
    GetModuleFileNameW(NULL, exe_dir, MAX_PATH - 1);
    WCHAR* slash = wcsrchr(exe_dir, L'\\');
    if (slash) *(slash + 1) = L'\0';
    WCHAR gov_exe[MAX_PATH];
    _snwprintf(gov_exe, MAX_PATH - 1, L"%lszrq-gov.exe", exe_dir);

    char pipe_a[96];
    snprintf(pipe_a, sizeof(pipe_a), "\\\\.\\pipe\\zrq-etw-%lu-%llu", (unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64());
    WCHAR args[384];
    _snwprintf(args, 383, L"etw-helper --parent-pid %lu --pipe %hs --owner-sid %hs", (unsigned long)GetCurrentProcessId(), pipe_a, sid);

    SHELLEXECUTEINFOW sei;
    memset(&sei, 0, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.hwnd = owner;
    sei.lpVerb = L"runas";
    sei.lpFile = gov_exe;
    sei.lpParameters = args;
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) {
        snprintf(g_status_msg, sizeof(g_status_msg), "ETW helper approval canceled — staying strictly non-elevated (Disk/Net cells remain n/a)");
        return;
    }
    if (zrq_probe_etw_connect_helper(pipe_a) == 0) {
        snprintf(g_status_msg, sizeof(g_status_msg), "Ephemeral metadata-only ETW helper connected (auto-stops on hide/close)");
    } else {
        snprintf(g_status_msg, sizeof(g_status_msg), "ETW helper failed to connect — staying non-elevated");
    }
}

static const char* disk_label_for_num(uint8_t dnum, char* fallback, size_t cap) {
    for (uint32_t d = 0; d < g_frame.disk_count; ++d) {
        if (g_frame.disks[d].disk_num == dnum) return g_frame.disks[d].label;
    }
    snprintf(fallback, cap, "Disk%u", (unsigned)dnum);
    return fallback;
}

static void format_disk_slices(const ZrqProcDiskIo* slices, uint8_t cnt, char* out, size_t cap) {
    out[0] = '\0';
    if (!slices || cnt == 0) return;
    size_t pos = 0;
    pos += (size_t)snprintf(out + pos, cap - pos, " [");
    int wrote = 0;
    for (uint8_t i = 0; i < cnt && i < 4 && pos + 36 < cap; ++i) {
        if (slices[i].read_bps == 0 && slices[i].write_bps == 0) continue;
        char fb[16], rs[20], ws[20];
        const char* lbl = disk_label_for_num(slices[i].disk_num, fb, sizeof(fb));
        tm_fmt_bps_mbs(slices[i].read_bps, rs, sizeof(rs));
        tm_fmt_bps_mbs(slices[i].write_bps, ws, sizeof(ws));
        pos += (size_t)snprintf(out + pos, cap - pos, "%s%s: R %s / W %s", wrote ? " | " : "", lbl, rs, ws);
        wrote++;
    }
    if (wrote == 0) out[0] = '\0';
    else snprintf(out + pos, cap - pos, "]");
}

// ============================================================================
// Crisp Responsive Dark-Mode Win11 GDI Presentation Layer
// ============================================================================

static void draw_txt(HDC hdc, HFONT f, COLORREF col, int x, int y, int w, int h, const char* s, UINT flags) {
    if (w <= 2 || h <= 2) return;
    RECT r = { x, y, x + w, y + h };
    WCHAR ws[512];
    MultiByteToWideChar(CP_UTF8, 0, s, -1, ws, 511);
    SelectObject(hdc, f);
    SetTextColor(hdc, col);
    DrawTextW(hdc, ws, -1, &r, flags | DT_NOPREFIX);
}

static void add_btn(HDC mem, int id, int x, int y, int w, int h, const char* label, COLORREF bg_col, COLORREF fg_col) {
    RECT r = { x, y, x + w, y + h };
    if(bg_col==wb.selection) {
        wb_gloss_box(mem,&r,sc(wb.radius),wb.selection_hi,wb.selection,wb.selection_rail);
    } else {
        HGDIOBJ ob=SelectObject(mem,GetStockObject(DC_BRUSH));
        HGDIOBJ op=SelectObject(mem,GetStockObject(DC_PEN));
        SetDCBrushColor(mem,bg_col);
        SetDCPenColor(mem,wb.border_control);
        RoundRect(mem,r.left,r.top,r.right,r.bottom,sc(wb.radius),sc(wb.radius));
        SelectObject(mem,ob); SelectObject(mem,op);
    }
    draw_txt(mem, g_f_bold, fg_col, x + sc(4), y, w - sc(8), h, label, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (g_tb_btn_cnt < 16) {
        g_tb_btns[g_tb_btn_cnt].rc = r;
        g_tb_btns[g_tb_btn_cnt].id = id;
        g_tb_btn_cnt++;
    }
}

static void draw_sparkline_axes(HDC hdc, RECT rc, const uint16_t* hist, uint16_t max_v, COLORREF col, const char* unit_max, const char* cur_lbl) {
    HBRUSH bg = CreateSolidBrush(wb.bg);
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);

    int pad_l = sc(38), pad_b = sc(14), pad_t = sc(4), pad_r = sc(6);
    RECT plot = { rc.left + pad_l, rc.top + pad_t, rc.right - pad_r, rc.bottom - pad_b };
    if (plot.right <= plot.left + 10 || plot.bottom <= plot.top + 10) return;

    // Subtle horizontal gridlines at 0%, 50%, 100%
    HPEN gpen = CreatePen(PS_DOT, 1, wb.panel);
    HGDIOBJ op = SelectObject(hdc, gpen);
    int mid_y = (plot.top + plot.bottom) / 2;
    MoveToEx(hdc, plot.left, plot.top, NULL); LineTo(hdc, plot.right, plot.top);
    MoveToEx(hdc, plot.left, mid_y, NULL);    LineTo(hdc, plot.right, mid_y);
    MoveToEx(hdc, plot.left, plot.bottom, NULL); LineTo(hdc, plot.right, plot.bottom);
    SelectObject(hdc, op);
    DeleteObject(gpen);

    draw_txt(hdc, g_f_small, wb.muted, rc.left + sc(2), plot.top - sc(4), pad_l - sc(4), sc(14), unit_max, DT_RIGHT | DT_SINGLELINE);
    draw_txt(hdc, g_f_small, wb.muted, rc.left + sc(2), mid_y - sc(6), pad_l - sc(4), sc(14), "50%", DT_RIGHT | DT_SINGLELINE);
    draw_txt(hdc, g_f_small, wb.muted, rc.left + sc(2), plot.bottom - sc(8), pad_l - sc(4), sc(14), "0%", DT_RIGHT | DT_SINGLELINE);
    draw_txt(hdc, g_f_small, wb.muted, plot.left, plot.bottom + sc(1), sc(90), sc(13), "120s ago", DT_LEFT | DT_SINGLELINE);
    draw_txt(hdc, g_f_small, wb.muted, plot.right - sc(110), plot.bottom + sc(1), sc(110), sc(13), cur_lbl, DT_RIGHT | DT_SINGLELINE);

    if (g_hist_len > 1 && max_v > 0) {
        HPEN lp = CreatePen(PS_SOLID, 2, col);
        HGDIOBJ op2 = SelectObject(hdc, lp);
        int W = plot.right - plot.left;
        int H = plot.bottom - plot.top;
        int n = g_hist_len;
        int start = (g_hist_head - n + HIST_LEN) % HIST_LEN;
        for (int i = 0; i < n; ++i) {
            uint16_t v = hist[(start + i) % HIST_LEN];
            if (v > max_v) v = max_v;
            int px = plot.left + (W * (HIST_LEN - n + i)) / (HIST_LEN - 1);
            int py = plot.bottom - (int)((uint64_t)H * v / max_v);
            if (i == 0) MoveToEx(hdc, px, py, NULL);
            else LineTo(hdc, px, py);
        }
        SelectObject(hdc, op2);
        DeleteObject(lp);
    }

    HPEN border = CreatePen(PS_SOLID, 1, wb.border);
    HGDIOBJ op3 = SelectObject(hdc, border);
    HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, rc.left, rc.top, rc.right, rc.bottom);
    SelectObject(hdc, ob);
    SelectObject(hdc, op3);
    DeleteObject(border);
}

static void draw_bar(HDC hdc, int x, int y, int w, int h, int pct, COLORREF fill) {
    if (pct < 0) pct = 0; if (pct > 100) pct = 100;
    RECT bg = { x, y, x + w, y + h };
    HBRUSH b0 = CreateSolidBrush(wb.panel); FillRect(hdc, &bg, b0); DeleteObject(b0);
    RECT fg = { x, y, x + (w * pct) / 100, y + h };
    HBRUSH b1 = CreateSolidBrush(fill); FillRect(hdc, &fg, b1); DeleteObject(b1);
}

static COLORREF metric_heat_color(uint32_t pm, COLORREF normal) {
    if (pm >= 600) return wb.error;
    if (pm >= 200) return wb.warn;
    if (pm >= 20)  return wb.text;
    return normal;
}

static void draw_metric_cell(HDC mem, const TmColSpec* col, int ry, int rh, const ZrqProcInfo* p, const TmAppGroup* g, int is_group) {
    char buf[48] = "";
    COLORREF c = wb.text;

    switch (col->col_id) {
        case TM_COL_PID:
            if (!is_group && p) snprintf(buf, sizeof(buf), "%u", p->pid);
            c = wb.muted;
            break;
        case TM_COL_CPU: {
            uint32_t pm = is_group ? g->cpu_permille : p->cpu_permille;
            snprintf(buf, sizeof(buf), "%u.%u%%", pm / 10, pm % 10);
            c = metric_heat_color(pm, wb.muted);
            break;
        }
        case TM_COL_MEM: {
            uint64_t b = is_group ? g->mem_priv_ws : p->priv_ws_bytes;
            tm_fmt_bytes(b, buf, sizeof(buf));
            c = b >= (500ULL * 1024 * 1024) ? wb.warn : wb.text;
            break;
        }
        case TM_COL_COMMIT: {
            uint64_t b = is_group ? g->mem_commit : p->priv_bytes;
            tm_fmt_bytes(b, buf, sizeof(buf));
            c = wb.muted;
            break;
        }
        case TM_COL_WS: {
            uint64_t b = is_group ? g->mem_ws : p->ws_bytes;
            tm_fmt_bytes(b, buf, sizeof(buf));
            c = wb.muted;
            break;
        }
        case TM_COL_DISK: {
            int etw_ok=g_frame.etw_providers&1;
            if (!etw_ok) {
                snprintf(buf, sizeof(buf), g_frame.etw_state == ZRQ_ETW_STARTING ? "..." : "n/a");
                c = wb.muted;
            } else {
                uint64_t bps = is_group ? (g->disk_r_bps + g->disk_w_bps) : (p->disk_r_bps + p->disk_w_bps);
                tm_fmt_bps_mbs(bps, buf, sizeof(buf));
                c = bps >= (5ULL * 1024 * 1024) ? wb.warn : (bps > 0 ? wb.text : wb.muted);
            }
            break;
        }
        case TM_COL_NET: {
            int etw_ok=g_frame.etw_providers&2;
            if (!etw_ok) {
                snprintf(buf, sizeof(buf), g_frame.etw_state == ZRQ_ETW_STARTING ? "..." : "n/a");
                c = wb.muted;
            } else {
                uint64_t bps = is_group ? (g->net_tx_bps + g->net_rx_bps) : (p->net_tx_bps + p->net_rx_bps);
                tm_fmt_bps_mbps(bps, buf, sizeof(buf));
                c = bps >= (125000ULL) ? wb.accent_text : (bps > 0 ? wb.text : wb.muted);
            }
            break;
        }
        case TM_COL_PROC_IO: {
            uint64_t kbs = is_group ? g->proc_io_kbs : (p->io_read_kbs + p->io_write_kbs);
            tm_fmt_kbs_rate(kbs, buf, sizeof(buf));
            c = kbs >= 2048 ? wb.ok : (kbs > 0 ? wb.muted : wb.muted);
            break;
        }
        case TM_COL_TCP_CONN: {
            uint32_t tc = is_group ? g->tcp_conns : p->tcp_conns;
            if (tc > 0) snprintf(buf, sizeof(buf), "%u conn", tc);
            else snprintf(buf, sizeof(buf), "-");
            c = tc > 0 ? wb.muted : wb.muted;
            break;
        }
        case TM_COL_GPU: {
            if (g_frame.gpu_pdh_state == ZRQ_GPU_STATE_WARMING) {
                snprintf(buf, sizeof(buf), "...");
                c = wb.muted;
            } else if (g_frame.gpu_pdh_state != ZRQ_GPU_STATE_OK) {
                snprintf(buf, sizeof(buf), "n/a");
                c = wb.muted;
            } else {
                uint32_t pm = is_group ? g->gpu_util_permille : p->gpu_util_permille;
                const char* eng = is_group ? g->gpu_eng_name : p->gpu_eng_name;
                if (pm >= 5 && eng[0]) {
                    const char* se = eng;
                    if (strcmp(eng, "Video Decode") == 0) se = "VidDec";
                    else if (strcmp(eng, "Video Encode") == 0) se = "VidEnc";
                    else if (strcmp(eng, "Video Proc") == 0) se = "VidPrc";
                    else if (strcmp(eng, "Compute") == 0) se = "Comp";
                    else if (strcmp(eng, "GDI Render") == 0) se = "GDI";
                    snprintf(buf, sizeof(buf), "%u.%u%% %.6s", pm / 10, pm % 10, se);
                } else {
                    snprintf(buf, sizeof(buf), "%u.%u%%", pm / 10, pm % 10);
                }
                c = pm >= 100 ? wb.accent_text : (pm > 0 ? wb.text : wb.muted);
            }
            break;
        }
        case TM_COL_GPU_MEM: {
            uint64_t vb = is_group ? g->gpu_vram_bytes : p->gpu_vram_bytes;
            if (vb >= 1024ULL * 1024ULL) tm_fmt_bytes(vb, buf, sizeof(buf));
            else if (g_frame.gpu_pdh_state == ZRQ_GPU_STATE_WARMING) snprintf(buf, sizeof(buf), "...");
            else snprintf(buf, sizeof(buf), "-");
            c = vb >= (256ULL * 1024 * 1024) ? wb.accent_text : (vb > 0 ? wb.text : wb.muted);
            break;
        }
        case TM_COL_THREADS:
            snprintf(buf, sizeof(buf), "%u", is_group ? g->threads : p->threads);
            c = wb.muted;
            break;
        case TM_COL_HANDLES: {
            uint32_t h = is_group ? g->handles : p->handles;
            snprintf(buf, sizeof(buf), "%u", h);
            c = h >= 10000 ? wb.error : wb.muted;
            break;
        }
    }
    draw_txt(mem, g_f_num, c, col->x, ry, col->w - sc(4), rh, buf, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

static void position_filter_edit(int W) {
    if (!g_filter_edit) return;
    int show = (g_tab == 0 || g_tab == 2 || g_tab == 3);
    ShowWindow(g_filter_edit, show ? SW_SHOW : SW_HIDE);
    if (show) {
        int ew = sc(178);
        MoveWindow(g_filter_edit, W - ew - sc(23), sc(59), ew, sc(21), TRUE);
    }
}

static void paint_tm(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    if (W <= 0 || H <= 0) { EndPaint(hwnd, &ps); return; }

    if (!g_back_dc || W != g_back_w || H != g_back_h) {
        if (g_back_dc) DeleteDC(g_back_dc);
        if (g_back_bmp) DeleteObject(g_back_bmp);
        g_back_dc = CreateCompatibleDC(hdc);
        g_back_bmp = CreateCompatibleBitmap(hdc, W, H);
        SelectObject(g_back_dc, g_back_bmp);
        g_back_w = W; g_back_h = H;
    }

    HDC mem = g_back_dc;
    FillRect(mem, &rc, g_br_bg);
    SetBkMode(mem, TRANSPARENT);
    g_tb_btn_cnt = 0;

    const char* labels[]={"Processes","Performance","Services","Startup","Flight Recorder"};
    const WCHAR glyphs[]={0xe71d,0xe9d9,0xe713,0xe7e8,0xe81c};
    int tx=sc(14);
    for(int i=0;i<5;i++) {
        int tw=sc(i==4?158:i==1?142:i==0?126:105);
        RECT r={tx,sc(6),tx+tw,sc(44)};
        tabs[i]=r;
        if(i==g_tab) {
            wb_fill_vertical(mem,&r,0,wb.panel_top,wb.panel_bottom);
            RECT line={tx+sc(10),r.bottom-sc(3),r.right-sc(10),r.bottom};
            SetDCBrushColor(mem,wb.selection_rail);
            FillRect(mem,&line,GetStockObject(DC_BRUSH));
        }
        wb_symbol(mem,tm_icons,(RECT){tx,r.top,tx+sc(34),r.bottom},glyphs[i],i==g_tab?wb.accent_text:wb.muted);
        draw_txt(mem,g_f_bold,i==g_tab?wb.text:wb.muted,tx+sc(35),r.top,tw-sc(35),sc(36),labels[i],DT_LEFT|DT_VCENTER|DT_SINGLELINE);
        tx+=tw+sc(4);
    }
    char live_pill[224];
    char gm_title[96] = "";
    {
        char loc[320] = "", gp[384] = "";
        if (GetEnvironmentVariableA("LOCALAPPDATA", loc, sizeof(loc)) > 0) {
            snprintf(gp, sizeof(gp), "%s\\ZeroRequiem\\gaming_active.json", loc);
            if (GetFileAttributesA(gp) != INVALID_FILE_ATTRIBUTES) {
                FILE* fp = fopen(gp, "rb");
                if (fp) {
                    char gb[512]; size_t gn = fread(gb, 1, sizeof(gb) - 1, fp); fclose(fp);
                    gb[gn] = '\0';
                    const char* kt = strstr(gb, "\"game_title\":\"");
                    if (kt) {
                        kt += 14;
                        size_t j = 0; while (kt[j] && kt[j] != '"' && j + 1 < sizeof(gm_title)) { gm_title[j] = kt[j]; j++; }
                        gm_title[j] = '\0';
                    }
                }
            }
        }
    }
    if (gm_title[0]) {
        snprintf(live_pill, sizeof(live_pill), "GAME MODE: %s  ·  %s · %ums · %.1fms · %d procs",
            gm_title, g_tm_paused ? "PAUSED" : "LIVE", g_tm_refresh_ms, (double)g_frame.collector_us / 1000.0, g_proc_cnt);
        draw_txt(mem, g_f_bold, wb.ok, tx + sc(8), sc(8), W - tx - sc(22), sc(28), live_pill, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else {
        snprintf(live_pill, sizeof(live_pill), "%s · %ums · collector %.1fms · %d procs",
            g_tm_paused ? "PAUSED" : "LIVE", g_tm_refresh_ms, (double)g_frame.collector_us / 1000.0, g_proc_cnt);
        draw_txt(mem, g_f_small, wb.muted, tx + sc(8), sc(8), W - tx - sc(22), sc(28), live_pill, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    // Row 2: Action & View Toolbar (tab-aware) + Labeled Filter Box
    int tb_y = sc(50);
    int tb_h = sc(38);
    RECT tb_bg = { sc(8), tb_y, W - sc(8), tb_y + tb_h };
    wb_fill_vertical(mem,&tb_bg,0,wb.surface_top,wb.surface_bottom);

    int bx = sc(14);
    if (g_tab == 0) {
        add_btn(mem, 101, bx, tb_y + sc(7), sc(74), sc(24), "Apps",    g_vm.view_mode == TM_VIEW_APPS    ? wb.selection : wb.panel, wb.text); bx += sc(78);
        add_btn(mem, 102, bx, tb_y + sc(7), sc(78), sc(24), "Details", g_vm.view_mode == TM_VIEW_DETAILS ? wb.selection : wb.panel, wb.text); bx += sc(82);
        add_btn(mem, 103, bx, tb_y + sc(7), sc(64), sc(24), "Tree",    g_vm.view_mode == TM_VIEW_TREE    ? wb.selection : wb.panel, wb.text); bx += sc(74);

        add_btn(mem, 104, bx, tb_y + sc(7), sc(108), sc(24), "Run new task", wb.selection, wb.accent_text); bx += sc(114);

        // End task button reflects whether current selection is user-terminable!
        int can_end = 0;
        if (g_vm.selected_row >= 0 && g_vm.selected_row < g_vm.row_count) {
            const TmViewRow* sr = &g_vm.rows[g_vm.selected_row];
            if (sr->kind == TM_ROW_GROUP) can_end = !(g_vm.groups[sr->group_idx].flags & ZRQ_PFLAG_PROTECTED);
            else if (sr->proc_idx >= 0) can_end = !(g_procs[sr->proc_idx].proc_flags & ZRQ_PFLAG_PROTECTED) && g_procs[sr->proc_idx].pid > 4;
        }
        add_btn(mem, 105, bx, tb_y + sc(7), sc(84), sc(24), "End task",
            wb.panel, can_end ? wb.error : wb.muted); bx += sc(90);
        if (g_vm.view_mode == TM_VIEW_APPS) {
            add_btn(mem, 106, bx, tb_y + sc(7), sc(78), sc(24), "Columns", wb.panel, wb.text); bx += sc(84);
        }
        add_btn(mem, 107, bx, tb_y + sc(7), sc(66), sc(24), g_tm_paused ? "Resume" : "Pause", wb.panel, wb.text); bx += sc(72);
        add_btn(mem, 108, bx, tb_y + sc(7), sc(64), sc(24), "Export", wb.panel, wb.text); bx += sc(70);
        // Live Disk+Net ETW on-demand toggle (zero UAC in Performance Log Users; explicit UAC approval ONLY if DENIED!)
        if (g_frame.etw_state == ZRQ_ETW_ACTIVE || g_frame.etw_state == ZRQ_ETW_HELPER) {
            add_btn(mem, 109, bx, tb_y + sc(7), sc(76), sc(24), g_frame.etw_providers==3?"ETW: On":"Partial", wb.panel, g_frame.etw_providers==3?wb.ok:wb.warn);
        } else if (g_frame.etw_state == ZRQ_ETW_DENIED) {
            add_btn(mem, 109, bx, tb_y + sc(7), sc(126), sc(24), "Enable ETW (UAC)", wb.panel, wb.text);
        } else {
            add_btn(mem, 109, bx, tb_y + sc(7), sc(76), sc(24), "ETW: Off", wb.panel, wb.muted);
        }
    } else if (g_tab == 2) {
        add_btn(mem, 201, bx, tb_y + sc(7), sc(150), sc(24), "Open services.msc", wb.selection, wb.accent_text); bx += sc(156);
        add_btn(mem, 203, bx, tb_y + sc(7), sc(84), sc(24), "Refresh", wb.panel, wb.text);
    } else if (g_tab == 3) {
        add_btn(mem, 202, bx, tb_y + sc(7), sc(186), sc(24), "Open Startup Settings", wb.selection, wb.accent_text); bx += sc(192);
        add_btn(mem, 203, bx, tb_y + sc(7), sc(84), sc(24), "Refresh", wb.panel, wb.text);
    } else if (g_tab == 4) {
        add_btn(mem, 204, bx, tb_y + sc(7), sc(154), sc(24), "Open JSONL Log", wb.selection, wb.accent_text);
    } else if (g_tab == 1) {
        add_btn(mem, 107, bx, tb_y + sc(7), sc(68), sc(24), g_tm_paused ? "Resume" : "Pause", wb.panel, wb.text); bx += sc(74);
        draw_txt(mem, g_f_small, wb.muted, bx + sc(8), tb_y, W - bx - sc(24), tb_h,
            "Click any drive or GPU adapter below to highlight details · 120-second rolling telemetry window", DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    if (g_tab == 0 || g_tab == 2 || g_tab == 3) {
        RECT filter={W-sc(238),tb_y+sc(4),W-sc(14),tb_y+sc(34)};
        FillRect(mem,&filter,g_br_inp);
        wb_symbol(mem,tm_icons,(RECT){filter.left,filter.top,filter.left+sc(34),filter.bottom},0xe721,wb.muted);
        SetDCBrushColor(mem,GetFocus()==g_filter_edit?wb.focus_ring:wb.border_control);
        FrameRect(mem,&filter,GetStockObject(DC_BRUSH));
    }

    int body_top = tb_y + tb_h + sc(6);
    int foot_h = sc(show_diagnostics?68:38);
    int body_bot = H - foot_h;

    if (g_tab == 0) {
        // PROCESSES TAB — Full-Width Responsive 2-Line Headers + Grouped Apps with Native Icons!
        tm_model_compute_columns(&g_vm, &g_frame, W, g_dpi);
        g_hdr_top = body_top;
        g_hdr_h = sc(44);
        RECT hdr_rc = { sc(8), g_hdr_top, W - sc(8), g_hdr_top + g_hdr_h };
        wb_fill_vertical(mem,&hdr_rc,0,wb.panel_top,wb.panel_bottom);

        for (int c = 0; c < g_vm.col_count; ++c) {
            const TmColSpec* cs = &g_vm.cols[c];
            int is_sort = (g_vm.view_mode != TM_VIEW_TREE && g_vm.sort_col == cs->col_id);
            if (is_sort) {
                RECT sr = { cs->x - sc(2), g_hdr_top, cs->x + cs->w + sc(2), g_hdr_top + g_hdr_h };
                HBRUSH sb = CreateSolidBrush(wb.panel); FillRect(mem, &sr, sb); DeleteObject(sb);
            }
            if (cs->col_id == TM_COL_NAME) {
                char nl[64];
                if (g_vm.view_mode == TM_VIEW_APPS) {
                    snprintf(nl, sizeof(nl), "Apps (%d) · Background (%d)%s", g_vm.app_group_count, g_vm.bg_group_count,
                        is_sort ? (g_vm.sort_desc ? " v" : " ^") : "");
                } else {
                    snprintf(nl, sizeof(nl), "%s (%d)%s", cs->label, g_vm.row_count,
                        is_sort ? (g_vm.sort_desc ? " v" : " ^") : "");
                }
                draw_txt(mem, g_f_bold, is_sort ? wb.accent_text : wb.text,
                    cs->x + sc(4), g_hdr_top, cs->w - sc(8), g_hdr_h, nl, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            } else {
                // Line 1: Bold System Total % (ALWAYS visible without horizontal scrolling!)
                if (cs->total_str[0]) {
                    COLORREF tc = wb.text;
                    if (cs->col_id == TM_COL_CPU) tc = metric_heat_color(g_frame.cpu_total_permille, wb.accent_text);
                    else if (cs->col_id == TM_COL_MEM) tc = wb.ok;
                    else if (cs->col_id == TM_COL_GPU) tc = wb.accent_text;
                    else if (cs->col_id == TM_COL_DISK) tc = wb.warn;
                    else if (cs->col_id == TM_COL_NET) tc = wb.accent_text;
                    draw_txt(mem, g_f_tot, tc, cs->x, g_hdr_top + sc(2), cs->w - sc(4), sc(22), cs->total_str, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                }
                // Line 2: Column Name + Sort Indicator (explicitly shows n/a or ... on missing GPU!)
                char cl[40];
                int gpu_missing = (cs->col_id == TM_COL_GPU && g_frame.gpu_pdh_state != ZRQ_GPU_STATE_OK);
                int etw_missing=(cs->col_id==TM_COL_DISK&&!(g_frame.etw_providers&1))||
                    (cs->col_id==TM_COL_NET&&!(g_frame.etw_providers&2));
                if (is_sort) {
                    snprintf(cl, sizeof(cl), "%s %s", cs->label, (gpu_missing || etw_missing) ? "(wait)" : (g_vm.sort_desc ? "v" : "^"));
                } else {
                    snprintf(cl, sizeof(cl), "%s", cs->label);
                }
                draw_txt(mem, g_f_small, is_sort ? wb.accent_text : wb.muted,
                    cs->x, g_hdr_top + sc(23), cs->w - sc(4), sc(18), cl, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            }
        }

        g_list_y = g_hdr_top + g_hdr_h + sc(2);
        g_row_h = sc(32);
        int vis = (body_bot - g_list_y) / g_row_h;
        list_bottom=g_list_y+vis*g_row_h;
        int max_scroll=g_vm.row_count>vis ? g_vm.row_count-vis : 0;
        if(g_vm.scroll_row>max_scroll) g_vm.scroll_row=max_scroll;
        if(!g_vm.row_count) draw_txt(mem,g_f_hdr,wb.muted,0,g_list_y+sc(48),W,sc(32),"No matching processes",DT_CENTER|DT_SINGLELINE);
        for (int i = 0; i < vis && (g_vm.scroll_row + i) < g_vm.row_count; ++i) {
            int idx = g_vm.scroll_row + i;
            const TmViewRow* row = &g_vm.rows[idx];
            int ry = g_list_y + i * g_row_h;
            RECT rrc = { sc(8), ry, W - sc(8), ry + g_row_h };

            if (row->kind == TM_ROW_SECTION) {
                HBRUSH sb = CreateSolidBrush(wb.surface); FillRect(mem, &rrc, sb); DeleteObject(sb);
                draw_txt(mem, g_f_bold, wb.accent_text, g_vm.cols[0].x + sc(4), ry, W - sc(32), g_row_h, row->section_label, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                continue;
            }

            if (idx == g_vm.selected_row) {
                HBRUSH sb = CreateSolidBrush(wb.selection); FillRect(mem, &rrc, sb); DeleteObject(sb);
            } else if (row->kind == TM_ROW_CHILD) {
                HBRUSH cb = CreateSolidBrush(wb.bg); FillRect(mem, &rrc, cb); DeleteObject(cb);
            } else if (i & 1) {
                HBRUSH ab = CreateSolidBrush(wb.bg); FillRect(mem, &rrc, ab); DeleteObject(ab);
            }

            int is_group = (row->kind == TM_ROW_GROUP);
            const TmAppGroup* gr = (is_group || row->kind == TM_ROW_CHILD) ? &g_vm.groups[row->group_idx] : NULL;
            const ZrqProcInfo* p = (row->proc_idx >= 0 && row->proc_idx < g_proc_cnt) ? &g_procs[row->proc_idx] : NULL;
            if (!is_group && !p) continue;

            // Column 0: Chevron + Native 16x16 App Icon + Clean Name + Count/Status Badges
            int nx = g_vm.cols[0].x + sc(4);
            int indent = 0;
            if (row->kind == TM_ROW_CHILD) indent = sc(24);
            else if (g_vm.view_mode == TM_VIEW_TREE && row->depth > 0) indent = sc((row->depth > 6 ? 6 : row->depth) * 14);

            if (is_group && gr->child_count > 1) {
                wb_symbol(mem,tm_icons,(RECT){nx,ry,nx+sc(16),ry+g_row_h},gr->is_expanded?0xe70d:0xe76c,wb.muted);
            }
            int icon_x = nx + (g_vm.view_mode == TM_VIEW_APPS ? sc(18) : 0) + indent;
            const char* icon_exe = is_group ? gr->exe_path : p->exe_path;
            HICON hico = get_cached_app_icon(icon_exe);
            int isz = sc(18);
            if (hico) DrawIconEx(mem, icon_x, ry + (g_row_h - isz) / 2, hico, isz, isz, 0, NULL, DI_NORMAL);

            char label[192];
            uint32_t rflags = is_group ? gr->flags : p->proc_flags;
            if (is_group) {
                if (gr->child_count > 1) {
                    snprintf(label, sizeof(label), "%s (%u)%s%s",
                        gr->display_name, gr->child_count,
                        (rflags & ZRQ_PFLAG_ECO_MODE) ? "   ·   Efficiency" : "",
                        (rflags & ZRQ_PFLAG_PROTECTED) ? "   ·   Protected" : "");
                } else {
                    snprintf(label, sizeof(label), "%s%s%s",
                        gr->display_name,
                        (rflags & ZRQ_PFLAG_ECO_MODE) ? "   ·   Efficiency" : "",
                        (rflags & ZRQ_PFLAG_PROTECTED) ? "   ·   Protected" : "");
                }
            } else if (row->kind == TM_ROW_CHILD) {
                if (p->win_title[0]) snprintf(label, sizeof(label), "%s  (PID %u)%s", p->win_title, p->pid, (rflags & ZRQ_PFLAG_ECO_MODE) ? " [Eco]" : "");
                else snprintf(label, sizeof(label), "%s  (PID %u)%s", p->name, p->pid, (rflags & ZRQ_PFLAG_ECO_MODE) ? " [Eco]" : "");
            } else {
                snprintf(label, sizeof(label), "%s%s%s", p->name,
                    (rflags & ZRQ_PFLAG_ECO_MODE) ? " [Eco]" : "",
                    (rflags & ZRQ_PFLAG_PROTECTED) ? " [Sys]" : "");
            }
            int text_x = icon_x + isz + sc(6);
            int text_w = (g_vm.cols[0].x + g_vm.cols[0].w) - text_x - sc(4);
            COLORREF name_c = row->kind==TM_ROW_CHILD?wb.muted:wb.text;
            draw_txt(mem, is_group && gr->child_count > 1 ? g_f_bold : g_f_ui, name_c, text_x, ry, text_w, g_row_h, label, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            for (int c = 1; c < g_vm.col_count; ++c) {
                draw_metric_cell(mem, &g_vm.cols[c], ry, g_row_h, p, gr, is_group);
            }
        }
    } else if (g_tab == 1) {
        // PERFORMANCE TAB — Upgraded Graphs w/ Axes + 8-Core Bars + Per-Drive Latency + Multi-Adapter WDDM & NVML GPU!
        int col_w = (W - sc(36)) / 2;
        int lx = sc(12), rx = lx + col_w + sc(12);
        int top_card_h = (body_bot - body_top - sc(16)) / 2;
        if (top_card_h < sc(220)) top_card_h = sc(220);

        // Card 1: CPU Total + 120s Graph + Per-Core Bars
        RECT c1 = { lx, body_top, lx + col_w, body_top + top_card_h };
        FillRect(mem, &c1, g_br_card);
        char c_hdr[96], c_cur[32];
        snprintf(c_hdr, sizeof(c_hdr), "CPU: %u.%u%% (%u logical cores)", g_frame.cpu_total_permille / 10, g_frame.cpu_total_permille % 10, g_frame.core_count);
        snprintf(c_cur, sizeof(c_cur), "Now: %u.%u%%", g_frame.cpu_total_permille / 10, g_frame.cpu_total_permille % 10);
        if(!g_frame.core_count) { strcpy(c_hdr,"CPU unavailable");strcpy(c_cur,"n/a"); }
        draw_txt(mem, g_f_hdr, wb.accent_text, lx + sc(12), body_top + sc(8), col_w - sc(24), sc(22), c_hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT sp1 = { lx + sc(12), body_top + sc(34), lx + col_w - sc(12), body_top + sc(114) };
        draw_sparkline_axes(mem, sp1, g_hist_cpu, 1000, wb.accent_text, "100%", c_cur);

        uint32_t nc = g_frame.core_count > 16 ? 16 : g_frame.core_count;
        for (uint32_t c = 0; c < nc; ++c) {
            int row = (int)(c / 2), col = (int)(c % 2);
            int bx2 = lx + sc(12) + col * ((col_w - sc(32)) / 2 + sc(8));
            int bw2 = (col_w - sc(32)) / 2;
            int by2 = body_top + sc(122) + row * sc(24);
            if (by2 + sc(18) > body_top + top_card_h) break;
            char cl[32]; snprintf(cl, sizeof(cl), "C%u %u%%", c, g_frame.core_permille[c] / 10);
            draw_txt(mem, g_f_small, wb.text, bx2, by2, sc(54), sc(18), cl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            draw_bar(mem, bx2 + sc(56), by2 + sc(4), bw2 - sc(60), sc(10), (int)(g_frame.core_permille[c] / 10),
                g_frame.core_permille[c] > 800 ? wb.error : wb.accent);
        }

        // Card 2: Memory, Commit, Paging & Kernel Pools
        RECT c2 = { rx, body_top, rx + col_w, body_top + top_card_h };
        FillRect(mem, &c2, g_br_card);
        uint64_t ram_u = g_frame.sys.ram_total_mb >= g_frame.sys.ram_avail_mb ? (g_frame.sys.ram_total_mb - g_frame.sys.ram_avail_mb) : 0;
        int ram_pct = g_frame.sys.ram_total_mb > 0 ? (int)((ram_u * 100ULL) / g_frame.sys.ram_total_mb) : 0;
        int com_pct = g_frame.sys.commit_limit_mb > 0 ? (int)((g_frame.sys.commit_used_mb * 100ULL) / g_frame.sys.commit_limit_mb) : 0;
        char m_cur[32]; snprintf(m_cur, sizeof(m_cur), "RAM: %d%%", ram_pct);
        draw_txt(mem, g_f_hdr, wb.ok, rx + sc(12), body_top + sc(8), col_w - sc(24), sc(22), "Memory, Commit & Paging", DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT sp2 = { rx + sc(12), body_top + sc(34), rx + col_w - sc(12), body_top + sc(114) };
        draw_sparkline_axes(mem, sp2, g_hist_mem, 1000, wb.ok, "100%", m_cur);
        char ml[256];
        snprintf(ml, sizeof(ml), "Physical RAM: %.1f / %.1f GiB (%d%%) · Available: %.1f GiB",
            (double)ram_u / 1024.0, (double)g_frame.sys.ram_total_mb / 1024.0, ram_pct, (double)g_frame.sys.ram_avail_mb / 1024.0);
        draw_txt(mem, g_f_ui, wb.text, rx + sc(12), body_top + sc(122), col_w - sc(24), sc(18), ml, DT_LEFT | DT_SINGLELINE);
        draw_bar(mem, rx + sc(12), body_top + sc(142), col_w - sc(24), sc(10), ram_pct, wb.ok);
        snprintf(ml, sizeof(ml), "Commit Charge: %.1f / %.1f GiB (%d%%) · Hard Faults: %llu/s",
            (double)g_frame.sys.commit_used_mb / 1024.0, (double)g_frame.sys.commit_limit_mb / 1024.0, com_pct, (unsigned long long)g_frame.hard_faults_ps);
        draw_txt(mem, g_f_ui, wb.text, rx + sc(12), body_top + sc(160), col_w - sc(24), sc(18), ml, DT_LEFT | DT_SINGLELINE);
        draw_bar(mem, rx + sc(12), body_top + sc(180), col_w - sc(24), sc(10), com_pct, com_pct >= 85 ? wb.error : wb.accent);
        snprintf(ml, sizeof(ml), "Pools: Nonpaged %llu MiB · Paged %llu MiB · Pagefile: %s",
            (unsigned long long)g_frame.sys.nonpaged_pool_mb, (unsigned long long)g_frame.sys.paged_pool_mb,
            g_frame.sys.pagefile_on_d ? "D: HDD (REGRESSION!)" : (g_frame.sys.pagefile_on_c ? "C: NVMe (OK)" : "unknown"));
        draw_txt(mem, g_f_small, g_frame.sys.pagefile_on_d ? wb.error : wb.muted, rx + sc(12), body_top + sc(198), col_w - sc(24), sc(20), ml, DT_LEFT | DT_SINGLELINE);

        // Card 3: Storage Active % Sparkline + Per-Drive Latency / Throughput / Queue Drilldown
        int r2y = body_top + top_card_h + sc(10);
        int r2h = body_bot - r2y - sc(4);
        RECT c3 = { lx, r2y, lx + col_w, r2y + r2h };
        FillRect(mem, &c3, g_br_card);
        char d_hdr[96], d_cur[32];
        snprintf(d_hdr, sizeof(d_hdr), "Storage (PDH PhysicalDisk): Active %u.%u%%", g_frame.disk_active_permille / 10, g_frame.disk_active_permille % 10);
        snprintf(d_cur, sizeof(d_cur), "Active: %u%%", (g_frame.disk_active_permille + 5) / 10);
        draw_txt(mem, g_f_hdr, wb.warn, lx + sc(12), r2y + sc(8), col_w - sc(24), sc(22), d_hdr, DT_LEFT | DT_SINGLELINE);
        RECT sp3 = { lx + sc(12), r2y + sc(32), lx + col_w - sc(12), r2y + sc(96) };
        draw_sparkline_axes(mem, sp3, g_hist_disk, 1000, wb.warn, "100%", d_cur);
        int dy = r2y + sc(104);
        for (uint32_t d = 0; d < g_frame.disk_count && dy + sc(22) < r2y + r2h - sc(22); ++d) {
            const ZrqDiskStat* ds = &g_frame.disks[d];
            if ((int)d == g_selected_disk) {
                RECT dr = { lx + sc(8), dy, lx + col_w - sc(8), dy + sc(20) };
                HBRUSH dbr = CreateSolidBrush(wb.panel); FillRect(mem, &dr, dbr); DeleteObject(dbr);
            }
            char dl[160], rstr[24], wstr[24];
            tm_fmt_kbs_rate(ds->read_kbs, rstr, sizeof(rstr));
            tm_fmt_kbs_rate(ds->write_kbs, wstr, sizeof(wstr));
            snprintf(dl, sizeof(dl), "%-9s  R:%-9s W:%-9s Lat:%4u.%u ms  Queue:%u.%u",
                ds->label, rstr, wstr, ds->avg_ms_x10 / 10, ds->avg_ms_x10 % 10, ds->queue_x10 / 10, ds->queue_x10 % 10);
            COLORREF dc = ds->avg_ms_x10 >= 250 ? wb.error : (ds->avg_ms_x10 >= 100 ? wb.warn : wb.text);
            draw_txt(mem, g_f_ui, dc, lx + sc(12), dy, col_w - sc(24), sc(20), dl, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            dy += sc(22);
        }
        {
            char dr_s[24], dw_s[24], dp_s[24], du_s[24], rec[220];
            tm_fmt_bps_mbs(g_frame.etw_disk_r_bps, dr_s, sizeof(dr_s));
            tm_fmt_bps_mbs(g_frame.etw_disk_w_bps, dw_s, sizeof(dw_s));
            tm_fmt_bps_mbs(g_frame.etw_disk_paging_bps, dp_s, sizeof(dp_s));
            tm_fmt_bps_mbs(g_frame.etw_disk_unk_bps + g_frame.etw_disk_exited_bps, du_s, sizeof(du_s));
            if(!(g_frame.etw_providers&1)) strcpy(rec,"ETW physical disk unavailable");
            else snprintf(rec, sizeof(rec), "ETW PhysDisk: R %s · W %s · Paging %s · Unk/Exit %s | Lost: %llu",
                dr_s, dw_s, dp_s, du_s, (unsigned long long)g_frame.etw_events_lost);
            draw_txt(mem, g_f_small, g_frame.etw_events_lost > 0 ? wb.error : wb.warn,
                lx + sc(12), r2y + r2h - sc(20), col_w - sc(24), sc(18), rec, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        }

        // Card 4: Multi-Adapter WDDM GPU + NVML Board Telemetry + Explicit Rate vs Cumulative Network!
        RECT c4 = { rx, r2y, rx + col_w, r2y + r2h };
        FillRect(mem, &c4, g_br_card);
        char g_cur[40];
        if (g_frame.gpu_pdh_state == ZRQ_GPU_STATE_OK) snprintf(g_cur, sizeof(g_cur), "WDDM: %u.%u%%", g_frame.gpu_wddm_permille / 10, g_frame.gpu_wddm_permille % 10);
        else snprintf(g_cur, sizeof(g_cur), "NVML: %llu%%", (unsigned long long)g_frame.sys.gpu_util_pct);
        draw_txt(mem, g_f_hdr, wb.accent_text, rx + sc(12), r2y + sc(8), col_w - sc(24), sc(22), "GPUs (WDDM Engines + NVML Board) & Network", DT_LEFT | DT_SINGLELINE);
        RECT sp4 = { rx + sc(12), r2y + sc(32), rx + col_w - sc(12), r2y + sc(96) };
        draw_sparkline_axes(mem, sp4, g_hist_gpu, 1000, wb.accent_text, "100%", g_cur);

        int gy = r2y + sc(102);
        for (uint32_t g = 0; g < g_frame.gpu_adapter_count && gy + sc(38) < r2y + r2h - sc(46); ++g) {
            const ZrqGpuAdapterInfo* ga = &g_frame.gpus[g];
            if (ga->is_software && ga->util_permille == 0 && ga->dedicated_used_mb == 0) continue;
            char gl1[220], gl2[220];
            snprintf(gl1, sizeof(gl1), "GPU %u: %s  |  WDDM Max: %u.%u%% (%s)",
                g, ga->name, ga->util_permille / 10, ga->util_permille % 10, ga->dominant_eng[0] ? ga->dominant_eng : "Idle");
            snprintf(gl2, sizeof(gl2), "   3D:%u.%u%%  Copy:%u.%u%%  VidDec:%u.%u%%  VidEnc:%u.%u%%  |  Ded:%llu/%lluM  Shr:%lluM",
                ga->eng_3d_pm / 10, ga->eng_3d_pm % 10, ga->eng_copy_pm / 10, ga->eng_copy_pm % 10,
                ga->eng_viddec_pm / 10, ga->eng_viddec_pm % 10, ga->eng_videnc_pm / 10, ga->eng_videnc_pm % 10,
                (unsigned long long)ga->dedicated_used_mb, (unsigned long long)ga->dedicated_total_mb, (unsigned long long)ga->shared_used_mb);
            draw_txt(mem, g_f_bold, wb.text, rx + sc(12), gy, col_w - sc(24), sc(18), gl1, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            draw_txt(mem, g_f_small, wb.muted, rx + sc(12), gy + sc(18), col_w - sc(24), sc(16), gl2, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            gy += sc(38);
        }
        if (g_frame.sys.gpu_ok && gy + sc(20) < r2y + r2h - sc(24)) {
            char nv[200];
            snprintf(nv, sizeof(nv), "NVIDIA Board (NVML): Util %llu%% · VRAM %llu/%llu MiB · %lluC · %lluW",
                (unsigned long long)g_frame.sys.gpu_util_pct, (unsigned long long)g_frame.sys.gpu_vram_used_mb,
                (unsigned long long)g_frame.sys.gpu_vram_total_mb, (unsigned long long)g_frame.sys.gpu_temp_c,
                (unsigned long long)(g_frame.sys.gpu_power_mw / 1000ULL));
            draw_txt(mem, g_f_small, wb.accent_text, rx + sc(12), gy, col_w - sc(24), sc(18), nv, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            gy += sc(20);
        }
        char rx_s[24], tx_s[24], etx_s[24], erx_s[24], elo_s[24], nl[260], nl2[240];
        tm_fmt_net_mbps(g_frame.net_rx_kbs, rx_s, sizeof(rx_s));
        tm_fmt_net_mbps(g_frame.net_tx_kbs, tx_s, sizeof(tx_s));
        tm_fmt_bps_mbps(g_frame.etw_net_ext_tx_bps, etx_s, sizeof(etx_s));
        tm_fmt_bps_mbps(g_frame.etw_net_ext_rx_bps, erx_s, sizeof(erx_s));
        tm_fmt_bps_mbps(g_frame.etw_net_lo_bps, elo_s, sizeof(elo_s));
        snprintf(nl, sizeof(nl), "NIC Live: RX %s · TX %s (%u%% link) | TCP Estab: %llu | Retrans: %u.%u/s (%llu boot)",
            rx_s, tx_s, (g_frame.net_util_permille + 5) / 10, (unsigned long long)g_frame.sys.tcp_curr_estab,
            g_frame.tcp_retrans_ps_x10 / 10, g_frame.tcp_retrans_ps_x10 % 10, (unsigned long long)g_frame.sys.tcp_retrans_segs);
        if(!(g_frame.etw_providers&2)) strcpy(nl2,"ETW network unavailable");
        else snprintf(nl2, sizeof(nl2), "ETW Net: Ext TX %s · RX %s | Loopback %s | %llu ev/s · Lost %llu",
            etx_s, erx_s, elo_s, (unsigned long long)g_frame.etw_events_ps, (unsigned long long)g_frame.etw_events_lost);
        draw_txt(mem, g_f_small, wb.accent_text, rx + sc(12), r2y + r2h - sc(38), col_w - sc(24), sc(18), nl, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_txt(mem, g_f_small, wb.muted, rx + sc(12), r2y + r2h - sc(20), col_w - sc(24), sc(18), nl2, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else if (g_tab == 2 || g_tab == 3) {
        // SERVICES / STARTUP READ-ONLY INVENTORY (with clear native control handoff!)
        // Every column owns a bounded RECT so long names ellipsize instead of
        // spilling into the next field or relying on font-dependent spaces.
        const InvRow* arr = (g_tab == 2) ? g_svc_rows : g_start_rows;
        int total = (g_tab == 2) ? g_svc_cnt : g_start_cnt;
        char flo[128]; lower_str(g_vm.filter, flo, sizeof(flo));
        RECT hdr_rc = { sc(8), body_top, W - sc(8), body_top + sc(28) };
        FillRect(mem, &hdr_rc, g_br_card);
        int margin = sc(14), gap = sc(12);
        int x0 = margin, w0, x1, w1, x2 = 0, w2 = 0, x3 = 0, w3 = 0, x4 = 0, w4 = 0;
        if (g_tab == 2) {
            int state_w = sc(86), start_w = sc(78), pid_w = sc(60);
            int flex = W - margin * 2 - gap * 4 - state_w - start_w - pid_w;
            if (flex < sc(300)) flex = sc(300);
            w0 = flex * 46 / 100;
            w1 = state_w;
            x1 = x0 + w0 + gap;
            x2 = x1 + w1 + gap; w2 = start_w;
            x3 = x2 + w2 + gap; w3 = pid_w;
            x4 = x3 + w3 + gap; w4 = W - margin - x4;
            if (w4 < sc(120)) w4 = sc(120);
            draw_txt(mem, g_f_bold, wb.text, x0, body_top, w0, sc(28), "Service name", DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            draw_txt(mem, g_f_bold, wb.text, x1, body_top, w1, sc(28), "State", DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            draw_txt(mem, g_f_bold, wb.text, x2, body_top, w2, sc(28), "Start", DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            draw_txt(mem, g_f_bold, wb.text, x3, body_top, w3, sc(28), "PID", DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            draw_txt(mem, g_f_bold, wb.text, x4, body_top, w4, sc(28), "Display name (read-only)", DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        } else {
            w0 = sc(248); w1 = sc(128);
            x1 = x0 + w0 + gap;
            x2 = x1 + w1 + gap; w2 = W - margin - x2;
            if (w2 < sc(180)) w2 = sc(180);
            draw_txt(mem, g_f_bold, wb.text, x0, body_top, w0, sc(28), "Startup entry", DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            draw_txt(mem, g_f_bold, wb.text, x1, body_top, w1, sc(28), "Source", DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            draw_txt(mem, g_f_bold, wb.text, x2, body_top, w2, sc(28), "Command, folder or service status (read-only)", DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        int y = body_top + sc(30), rh = sc(24), skipped = 0;
        int count=0;
        for(int i=0;i<total;i++) if(!flo[0]||ci_contains(arr[i].col0,flo)||ci_contains(arr[i].col1,flo)||ci_contains(arr[i].col4,flo)) count++;
        int last=count-(body_bot-y-1)/rh;
        if(g_inv_scroll>last) g_inv_scroll=last>0?last:0;
        for (int i = 0; i < total && y + rh < body_bot; ++i) {
            if (flo[0] && !ci_contains(arr[i].col0, flo) && !ci_contains(arr[i].col1, flo) && !ci_contains(arr[i].col4, flo)) continue;
            if (skipped < g_inv_scroll) { skipped++; continue; }
            if (g_tab == 2) {
                int running = strcmp(arr[i].col2, "Running") == 0;
                draw_txt(mem, g_f_ui, wb.text, x0, y, w0, rh, arr[i].col0, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                draw_txt(mem, g_f_ui, running ? wb.ok : wb.muted, x1, y, w1, rh, arr[i].col2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                draw_txt(mem, g_f_ui, wb.muted, x2, y, w2, rh, arr[i].col3, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                draw_txt(mem, g_f_ui, wb.muted, x3, y, w3, rh, arr[i].col4, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                draw_txt(mem, g_f_ui, wb.text, x4, y, w4, rh, arr[i].col1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            } else {
                draw_txt(mem, g_f_ui, wb.text, x0, y, w0, rh, arr[i].col0, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                draw_txt(mem, g_f_ui, wb.accent_text, x1, y, w1, rh, arr[i].col1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                draw_txt(mem, g_f_ui, wb.muted, x2, y, w2, rh, arr[i].col4, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            }
            y += rh;
        }
    } else if (g_tab == 4) {
        // FLIGHT RECORDER + "WHAT'S SLOW" AUTOMATIC DIAGNOSTICS SUMMARY
        int crit_cnt = 0, warn_cnt = 0;
        for (int i = 0; i < g_flight_cnt; ++i) {
            if (strstr(g_flight_lines[i], "[CRIT]")) crit_cnt++;
            else if (strstr(g_flight_lines[i], "[WARN]")) warn_cnt++;
        }
        const ZrqProcInfo* top_cpu = NULL;
        const ZrqProcInfo* top_mem = NULL;
        for (int i = 0; i < g_proc_cnt; ++i) {
            if (!top_cpu || g_procs[i].cpu_permille > top_cpu->cpu_permille) top_cpu = &g_procs[i];
            if (!top_mem || g_procs[i].priv_ws_bytes > top_mem->priv_ws_bytes) top_mem = &g_procs[i];
        }
        const ZrqDiskStat* slow_d = NULL;
        for (uint32_t d = 0; d < g_frame.disk_count; ++d) {
            if (!slow_d || g_frame.disks[d].avg_ms_x10 > slow_d->avg_ms_x10) slow_d = &g_frame.disks[d];
        }
        char values[4][100],details[4][140],memory[24]="—";
        const char *metrics[]={"Highest CPU","Largest private working set","Committed memory","Highest disk latency"};
        if(top_cpu) snprintf(values[0],100,"%u.%u%%",top_cpu->cpu_permille/10,top_cpu->cpu_permille%10);
        else strcpy(values[0],"—");
        if(top_mem) tm_fmt_bytes(top_mem->priv_ws_bytes,memory,sizeof(memory));
        strcpy(values[1],memory);
        if(g_frame.sys.commit_limit_mb) snprintf(values[2],100,"%llu%%",(unsigned long long)(g_frame.sys.commit_used_mb*100/g_frame.sys.commit_limit_mb));
        else strcpy(values[2],"—");
        if(slow_d) snprintf(values[3],100,"%u.%u ms",slow_d->avg_ms_x10/10,slow_d->avg_ms_x10%10);
        else strcpy(values[3],"—");
        snprintf(details[0],140,"%s  ·  PID %u",top_cpu?top_cpu->name:"—",top_cpu?top_cpu->pid:0);
        snprintf(details[1],140,"%s  ·  PID %u",top_mem?top_mem->name:"—",top_mem?top_mem->pid:0);
        snprintf(details[2],140,"%llu of %llu MiB",(unsigned long long)g_frame.sys.commit_used_mb,(unsigned long long)g_frame.sys.commit_limit_mb);
        snprintf(details[3],140,"%s",slow_d?slow_d->label:"No data");
        int step=(W-sc(22))/4;
        for(int i=0;i<4;i++) {
            int x=sc(14)+i*step;
            RECT card={x,body_top+sc(8),x+step-sc(8),body_top+sc(112)};
            FillRect(mem,&card,g_br_card);
            UINT flags=DT_LEFT|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS;
            draw_txt(mem,g_f_ui,wb.muted,x+sc(14),body_top+sc(16),step-sc(32),sc(24),metrics[i],flags);
            draw_txt(mem,g_f_tot,wb.text,x+sc(14),body_top+sc(40),step-sc(32),sc(32),values[i],flags);
            draw_txt(mem,g_f_small,wb.muted,x+sc(14),body_top+sc(74),step-sc(32),sc(22),details[i],flags);
        }
        char heading[160];
        snprintf(heading,sizeof(heading),"Recent events     ·     %d critical     ·     %d warnings",crit_cnt,warn_cnt);
        draw_txt(mem,g_f_hdr,crit_cnt?wb.error:warn_cnt?wb.warn:wb.text,sc(18),body_top+sc(132),W-sc(36),sc(26),heading,DT_LEFT|DT_SINGLELINE);
        int y=body_top+sc(170),rh=sc(26);
        int last=g_flight_cnt-(body_bot-y-1)/rh;
        if(g_inv_scroll>last) g_inv_scroll=last>0?last:0;
        if(!g_flight_cnt) draw_txt(mem,g_f_ui,wb.muted,sc(18),y,W-sc(36),rh,"No events recorded in this session.",DT_LEFT|DT_SINGLELINE);
        for (int i = 0; i < g_flight_cnt && y + rh < body_bot; ++i) {
            int idx = (g_flight_head - 1 - i - g_inv_scroll + MAX_FLIGHT_LINES * 4) % MAX_FLIGHT_LINES;
            if (i + g_inv_scroll >= g_flight_cnt) break;
            const char* ln = g_flight_lines[idx];
            COLORREF c = strstr(ln, "[CRIT]") ? wb.error : (strstr(ln, "[WARN]") ? wb.warn : wb.muted);
            draw_txt(mem, g_f_ui, c, sc(14), y, W - sc(28), rh, ln, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            y += rh;
        }
    }

    // Expanded 3-Line Diagnostics Footer:
    //   Line 1: Memory (PrivWS / Commit / TotalWS) + GPU + Ancestry
    //   Line 2: Physical Disk R/W + Per-Physical-Disk Breakdown + Generic Proc I/O (incl. cache) + External/Loopback Net
    //   Line 3: Live ETW Reconciliation & Status Bar
    RECT foot_rc = { sc(8), body_bot + sc(2), W - sc(8), H - sc(4) };
    FillRect(mem, &foot_rc, g_br_card);
    if (show_diagnostics && g_tab == 0 && g_vm.selected_row >= 0 && g_vm.selected_row < g_vm.row_count && g_vm.rows[g_vm.selected_row].kind != TM_ROW_SECTION) {
        const TmViewRow* sr = &g_vm.rows[g_vm.selected_row];
        char fl1[512] = "", fl2[512] = "";
        char m_pws[24], m_com[24], m_ws[24], g_ded[24], g_shr[24];
        char dr_s[24], dw_s[24], pio_s[24], ntx_s[24], nrx_s[24], nlo_s[24], dslices[220];
        if (sr->kind == TM_ROW_GROUP && g_vm.groups[sr->group_idx].child_count > 1) {
            const TmAppGroup* g = &g_vm.groups[sr->group_idx];
            tm_fmt_bytes(g->mem_priv_ws, m_pws, sizeof(m_pws));
            tm_fmt_bytes(g->mem_commit, m_com, sizeof(m_com));
            tm_fmt_bytes(g->mem_ws, m_ws, sizeof(m_ws));
            tm_fmt_bytes(g->gpu_vram_bytes, g_ded, sizeof(g_ded));
            tm_fmt_bytes(g->gpu_shared_bytes, g_shr, sizeof(g_shr));
            tm_fmt_bps_mbs(g->disk_r_bps, dr_s, sizeof(dr_s));
            tm_fmt_bps_mbs(g->disk_w_bps, dw_s, sizeof(dw_s));
            tm_fmt_kbs_rate(g->proc_io_kbs, pio_s, sizeof(pio_s));
            tm_fmt_bps_mbps(g->net_tx_bps, ntx_s, sizeof(ntx_s));
            tm_fmt_bps_mbps(g->net_rx_bps, nrx_s, sizeof(nrx_s));
            tm_fmt_bps_mbps(g->net_lo_bps, nlo_s, sizeof(nlo_s));
            format_disk_slices(g->disk_io, g->disk_io_cnt, dslices, sizeof(dslices));
            snprintf(fl1, sizeof(fl1), "%s (%u procs) · PrivWS %s | Commit %s | TotalWS %s | GPU %u.%u%% (%s) VRAM %s (Shr %s) | Thr %u Hnd %u",
                g->display_name, g->child_count, m_pws, m_com, m_ws,
                g->gpu_util_permille / 10, g->gpu_util_permille % 10, g->gpu_eng_name[0] ? g->gpu_eng_name : "Idle",
                g_ded, g_shr, g->threads, g->handles);
            snprintf(fl2, sizeof(fl2), "Phys Disk: R %s / W %s%s | Proc I/O (incl. cache): %s | Net Ext: TX %s / RX %s (Lo %s, %u conn)",
                dr_s, dw_s, dslices, pio_s, ntx_s, nrx_s, nlo_s, g->tcp_conns);
        } else if (sr->proc_idx >= 0 && sr->proc_idx < g_proc_cnt) {
            const ZrqProcInfo* sp = &g_procs[sr->proc_idx];
            char anc[160]; build_ancestry_str(sp->pid, anc, sizeof(anc));
            tm_fmt_bytes(sp->priv_ws_bytes, m_pws, sizeof(m_pws));
            tm_fmt_bytes(sp->priv_bytes, m_com, sizeof(m_com));
            tm_fmt_bytes(sp->ws_bytes, m_ws, sizeof(m_ws));
            tm_fmt_bytes(sp->gpu_vram_bytes, g_ded, sizeof(g_ded));
            tm_fmt_bps_mbs(sp->disk_r_bps, dr_s, sizeof(dr_s));
            tm_fmt_bps_mbs(sp->disk_w_bps, dw_s, sizeof(dw_s));
            tm_fmt_kbs_rate(sp->io_read_kbs + sp->io_write_kbs, pio_s, sizeof(pio_s));
            tm_fmt_bps_mbps(sp->net_tx_bps, ntx_s, sizeof(ntx_s));
            tm_fmt_bps_mbps(sp->net_rx_bps, nrx_s, sizeof(nrx_s));
            tm_fmt_bps_mbps(sp->net_lo_bps, nlo_s, sizeof(nlo_s));
            format_disk_slices(sp->disk_io, sp->disk_io_cnt, dslices, sizeof(dslices));
            snprintf(fl1, sizeof(fl1), "%s [%s PID %u] · PrivWS %s | Commit %s | WS %s | GPU %u.%u%% (%s) VRAM %s | Faults %llu/s | %s",
                sp->app_name, sp->name, sp->pid, m_pws, m_com, m_ws,
                sp->gpu_util_permille / 10, sp->gpu_util_permille % 10, sp->gpu_eng_name[0] ? sp->gpu_eng_name : "Idle",
                g_ded, (unsigned long long)sp->page_faults_ps, anc);
            snprintf(fl2, sizeof(fl2), "Phys Disk: R %s / W %s%s | Proc I/O (incl. cache): %s | Net Ext: TX %s / RX %s (Lo %s, %u conn)",
                dr_s, dw_s, dslices, pio_s, ntx_s, nrx_s, nlo_s, sp->tcp_conns);
        }
        draw_txt(mem, g_f_small, wb.text, sc(14), body_bot + sc(4),  W - sc(28), sc(19), fl1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_txt(mem, g_f_small, wb.muted, sc(14), body_bot + sc(23), W - sc(28), sc(19), fl2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    char status_line[340];
    if (g_status_msg[0]) {
        snprintf(status_line, sizeof(status_line), "%s", g_status_msg);
    } else if (g_frame.etw_state == ZRQ_ETW_ACTIVE || g_frame.etw_state == ZRQ_ETW_HELPER) {
        char ed_s[20], en_s[20], elo_s[20];
        tm_fmt_bps_mbs(g_frame.etw_disk_r_bps + g_frame.etw_disk_w_bps, ed_s, sizeof(ed_s));
        tm_fmt_bps_mbps(g_frame.etw_net_ext_tx_bps + g_frame.etw_net_ext_rx_bps, en_s, sizeof(en_s));
        tm_fmt_bps_mbps(g_frame.etw_net_lo_bps, elo_s, sizeof(elo_s));
        snprintf(status_line, sizeof(status_line),
            "ETW Disk+Net: %s (%llu ev/s, %llu lost) · PhysDisk %s · ExtNet %s (Lo %s) · Memory=PrivWS · Right-click for actions",
            g_frame.etw_state == ZRQ_ETW_HELPER ? "Helper" : "Active (non-elevated)",
            (unsigned long long)g_frame.etw_events_ps, (unsigned long long)g_frame.etw_events_lost, ed_s, en_s, elo_s);
    } else if (g_frame.etw_state == ZRQ_ETW_DENIED) {
        snprintf(status_line, sizeof(status_line),
            "ETW Disk+Net: Access Denied (not in Performance Log Users) — click 'Enable ETW (UAC)' for ephemeral metadata-only collector · Memory=PrivWS");
    } else {
        snprintf(status_line, sizeof(status_line),
            "ETW Disk+Net: Off (click 'ETW: Off' to enable live physical Disk MB/s & Network Mbps) · Memory=PrivWS · Right-click for actions");
    }
    if(!g_status_msg[0]&&g_frame.etw_providers&&g_frame.etw_providers!=3)
        snprintf(status_line,sizeof(status_line),"ETW %s unavailable (Windows error %u)",g_frame.etw_providers&1?"network":"disk",g_frame.etw_last_err);
    else if(!show_diagnostics&&!g_status_msg[0]&&!g_frame.etw_events_lost&&g_frame.etw_state==ZRQ_ETW_ACTIVE)
        snprintf(status_line,sizeof(status_line),"%d processes    ·    Disk and network tracking active    ·    %s",
            g_proc_cnt,g_tab==0?"Right-click a process for actions":"Press 1–5 to switch views");
    diagnostic_toggle=(RECT){W-sc(162),H-sc(34),W-sc(14),H-sc(6)};
    draw_txt(mem,g_f_bold,wb.accent_text,diagnostic_toggle.left,diagnostic_toggle.top,sc(142),sc(28),
        show_diagnostics?"Hide diagnostics":"Diagnostics",DT_RIGHT|DT_VCENTER|DT_SINGLELINE);
    draw_txt(mem, g_f_small, g_frame.etw_events_lost > 0 ? wb.error : wb.muted,
        sc(18), H-sc(30), W-sc(192), sc(20), status_line, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    BitBlt(hdc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
    EndPaint(hwnd, &ps);
}

static void show_tm_window(void) {
    if (!g_tm_hwnd) return;
    g_tm_visible = 1;
    tm_sample_now();
    RECT rc; GetClientRect(g_tm_hwnd, &rc);
    position_filter_edit(rc.right - rc.left);
    ShowWindow(g_tm_hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(g_tm_hwnd);
    if (!g_tm_paused) SetTimer(g_tm_hwnd, ID_TM_REFRESH, g_tm_refresh_ms, NULL);
    InvalidateRect(g_tm_hwnd, NULL, FALSE);
}

static void hide_tm_window(void) {
    if (!g_tm_hwnd) return;
    // Foreground-only UI refresh: stop UI timer, free offscreen DIB, AND close GPU PDH query while hidden!
    KillTimer(g_tm_hwnd, ID_TM_REFRESH);
    ShowWindow(g_tm_hwnd, SW_HIDE);
    g_tm_visible = 0;
    if (g_back_dc)  { DeleteDC(g_back_dc); g_back_dc = NULL; }
    if (g_back_bmp) { DeleteObject(g_back_bmp); g_back_bmp = NULL; }
    g_back_w = 0; g_back_h = 0;
    zrq_probe_release_ui_queries();
}

static int hit_process_row(int y) {
    if (g_tab != 0 || y < g_list_y || y>=list_bottom || g_row_h <= 0) return -1;
    int row = g_vm.scroll_row + (y - g_list_y) / g_row_h;
    if (row >= 0 && row < g_vm.row_count) return row;
    return -1;
}

static LRESULT CALLBACK tm_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_TM_ACTIVATE:
            // Re-enter the same sampling and refresh path as a tray click.
            if (!g_tm_visible) show_tm_window();
            else {
                if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            }
            return 0;
        case WM_SETTINGCHANGE: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case 0x0320:
            if(wb_refresh_colors()) {
                wb_replace_brush(&g_br_bg,wb.bg); wb_replace_brush(&g_br_inp,wb.panel);
                wb_replace_brush(&g_br_card,wb.surface); wb_replace_brush(&g_br_card2,wb.surface);
                RedrawWindow(hwnd,NULL,NULL,RDW_INVALIDATE|RDW_ALLCHILDREN);
            }
            break;
        case WM_GETMINMAXINFO: {
            MINMAXINFO* mm = (MINMAXINFO*)lp;
            mm->ptMinTrackSize.x = sc(1080);
            mm->ptMinTrackSize.y = sc(480);
            return 0;
        }
        case WM_TIMER:
            if (wp == ID_TM_REFRESH && g_tm_visible && !g_tm_paused && !process_menu_open) {
                tm_sample_now();
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;

        case WM_SIZE:
            position_filter_edit(LOWORD(lp));
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;

        case WM_DPICHANGED: {
            g_dpi=wb_move_dpi((RECT*)lp,HIWORD(wp),1080,540);
            const RECT* nr = (const RECT*)lp;
            if (nr) SetWindowPos(hwnd, NULL, nr->left, nr->top, nr->right - nr->left, nr->bottom - nr->top, SWP_NOZORDER | SWP_NOACTIVATE);
            recreate_tm_fonts();
            RECT cr; GetClientRect(hwnd, &cr);
            position_filter_edit(cr.right - cr.left);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        case WM_COMMAND:
            if (LOWORD(wp) == ID_TM_FILTER_EDIT && HIWORD(wp) == EN_CHANGE) {
                WCHAR wf[128]; GetWindowTextW(g_filter_edit, wf, 127);
                WideCharToMultiByte(CP_UTF8, 0, wf, -1, g_vm.filter, sizeof(g_vm.filter) - 1, NULL, NULL);
                g_vm.scroll_row = 0;
                g_inv_scroll = 0;
                tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            break;

        case WM_CTLCOLOREDIT: {
            HDC eh = (HDC)wp;
            SetTextColor(eh, wb.text);
            SetBkColor(eh, wb.panel);
            return (LRESULT)g_br_inp;
        }

        case WM_MOUSEWHEEL: {
            static int carry;
            int step=-wb_wheel_steps(&carry,wp);
            if(!step) return 0;
            if (g_tab == 0) {
                g_vm.scroll_row += step;
                if (g_vm.scroll_row < 0) g_vm.scroll_row = 0;
                if (g_vm.scroll_row >= g_vm.row_count) g_vm.scroll_row = g_vm.row_count > 0 ? g_vm.row_count - 1 : 0;
            } else {
                if(g_tab!=1) g_inv_scroll += step;
                if (g_inv_scroll < 0) g_inv_scroll = 0;
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            int y = (short)HIWORD(lp);
            int row = hit_process_row(y);
            if (row >= 0 && g_vm.rows[row].kind == TM_ROW_GROUP) {
                tm_model_toggle_expand(&g_vm, row);
                tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }

        case WM_RBUTTONUP: {
            int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
            SetFocus(hwnd);
            POINT pt = { x, y };
            ClientToScreen(hwnd, &pt);
            if (g_tab == 0 && y >= g_hdr_top && y <= g_hdr_top + g_hdr_h) {
                show_columns_menu(hwnd, pt);
                return 0;
            }
            int row = hit_process_row(y);
            if (row >= 0 && g_vm.rows[row].kind != TM_ROW_SECTION) {
                tm_model_select_row(&g_vm, row, g_procs);
                InvalidateRect(hwnd, NULL, FALSE);
                UpdateWindow(hwnd);
                show_process_context_menu(hwnd, pt);
            }
            return 0;
        }

        case WM_CONTEXTMENU: {
            if ((int)(short)LOWORD(lp) == -1 && (int)(short)HIWORD(lp) == -1 && g_tab == 0 && g_vm.selected_row >= 0) {
                // Keyboard Shift+F10 / Context Menu key!
                POINT pt = { sc(120), g_list_y + (g_vm.selected_row - g_vm.scroll_row) * g_row_h + sc(16) };
                ClientToScreen(hwnd, &pt);
                show_process_context_menu(hwnd, pt);
                return 0;
            }
            break;
        }

        case WM_LBUTTONDOWN: {
            int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
            SetFocus(hwnd);
            POINT pt={x,y};
            if(PtInRect(&diagnostic_toggle,pt)) {
                show_diagnostics=!show_diagnostics;
                InvalidateRect(hwnd,NULL,FALSE);
                return 0;
            }
            for(int i=0;i<5;i++) if(PtInRect(&tabs[i],pt))
                return SendMessageW(hwnd,WM_KEYDOWN,'1'+i,0);
            // 2. Action Toolbar Buttons
            for (int bi = 0; bi < g_tb_btn_cnt; ++bi) {
                if (x >= g_tb_btns[bi].rc.left && x <= g_tb_btns[bi].rc.right &&
                    y >= g_tb_btns[bi].rc.top  && y <= g_tb_btns[bi].rc.bottom) {
                    int bid = g_tb_btns[bi].id;
                    if (bid == 101) { g_vm.view_mode = TM_VIEW_APPS;    tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt); }
                    else if (bid == 102) { g_vm.view_mode = TM_VIEW_DETAILS; tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt); }
                    else if (bid == 103) { g_vm.view_mode = TM_VIEW_TREE;    tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt); }
                    else if (bid == 104) { show_run_new_task_dialog(hwnd); }
                    else if (bid == 105) { exec_process_action(hwnd, IDC_ACT_END_PROC); }
                    else if (bid == 106) {
                        POINT pt = { g_tb_btns[bi].rc.left, g_tb_btns[bi].rc.bottom };
                        ClientToScreen(hwnd, &pt);
                        show_columns_menu(hwnd, pt);
                    }
                    else if (bid == 107) {
                        g_tm_paused = !g_tm_paused;
                        if(!g_tm_paused) skip_pause_gap=1;
                        if (g_tm_paused) KillTimer(hwnd, ID_TM_REFRESH); else SetTimer(hwnd, ID_TM_REFRESH, g_tm_refresh_ms, NULL);
                    }
                    else if (bid == 108) { export_snapshot_csv(); }
                    else if (bid == 109) {
                        g_status_msg[0] = '\0';
                        if (g_frame.etw_state == ZRQ_ETW_ACTIVE || g_frame.etw_state == ZRQ_ETW_HELPER) {
                            zrq_probe_set_etw_enabled(0);
                            tm_sample_now();
                        } else if (g_frame.etw_state == ZRQ_ETW_DENIED) {
                            launch_uac_etw_helper(hwnd);
                            tm_sample_now();
                        } else {
                            zrq_probe_set_etw_enabled(1);
                            tm_sample_now();
                        }
                    }
                    else if (bid == 201) { ShellExecuteW(hwnd, L"open", L"services.msc", NULL, NULL, SW_SHOWNORMAL); }
                    else if (bid == 202) { ShellExecuteW(hwnd, L"open", L"ms-settings:startupapps", NULL, NULL, SW_SHOWNORMAL); }
                    else if (bid == 203) { if (g_tab == 2) load_services_lazy(); if (g_tab == 3) load_startup_lazy(); }
                    else if (bid == 204) { g_pending_event = 3; }
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }
            // 3. Processes Column Header Sort
            if (g_tab == 0 && y >= g_hdr_top && y <= g_hdr_top + g_hdr_h) {
                int col_id = tm_model_hit_column(&g_vm, x);
                if (col_id >= 0) {
                    tm_model_click_sort(&g_vm, col_id);
                    tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            // 4. Processes Row Click (Chevron toggles expand; row selects!)
            if (g_tab == 0 && y >= g_list_y) {
                int row = hit_process_row(y);
                if (row >= 0 && g_vm.rows[row].kind != TM_ROW_SECTION) {
                    tm_model_select_row(&g_vm, row, g_procs);
                    if (g_vm.rows[row].kind == TM_ROW_GROUP && x < g_vm.cols[0].x + sc(26)) {
                        tm_model_toggle_expand(&g_vm, row);
                        tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt);
                    }
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            return 0;
        }

        case WM_KEYDOWN: {
            int ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (wp == VK_ESCAPE) { if (g_has_tray) hide_tm_window(); else g_pending_event = 5; return 0; }
            if (wp >= '1' && wp <= '5' && !ctrl) {
                g_tab = (int)(wp - '1'); g_inv_scroll = 0;
                if (g_tab == 2 && !g_svc_loaded) load_services_lazy();
                if (g_tab == 3 && !g_start_loaded) load_startup_lazy();
                RECT cr; GetClientRect(hwnd, &cr);
                position_filter_edit(cr.right - cr.left);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if(wp==VK_F4) { show_diagnostics=!show_diagnostics; InvalidateRect(hwnd,NULL,FALSE); return 0; }
            if (ctrl && wp == 'N') { show_run_new_task_dialog(hwnd); return 0; }
            if (ctrl && wp == 'F' && g_filter_edit) { SetFocus(g_filter_edit); return 0; }
            if (wp == 'T' && !ctrl && g_tab == 0) {
                g_vm.view_mode = (g_vm.view_mode == TM_VIEW_TREE) ? TM_VIEW_APPS : TM_VIEW_TREE;
                tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (wp == 'D' && !ctrl && g_tab == 0) {
                g_vm.view_mode = (g_vm.view_mode == TM_VIEW_DETAILS) ? TM_VIEW_APPS : TM_VIEW_DETAILS;
                tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (wp == VK_SPACE) {
                g_tm_paused = !g_tm_paused;
                        if(!g_tm_paused) skip_pause_gap=1;
                if (g_tm_paused) KillTimer(hwnd, ID_TM_REFRESH); else SetTimer(hwnd, ID_TM_REFRESH, g_tm_refresh_ms, NULL);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (wp == VK_F5) { tm_sample_now(); if (g_tab == 2) load_services_lazy(); if (g_tab == 3) load_startup_lazy(); InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (wp == VK_DELETE && g_tab == 0) { exec_process_action(hwnd, IDC_ACT_END_PROC); return 0; }
            if ((wp == VK_RIGHT || wp == VK_LEFT) && g_tab == 0 && g_vm.selected_row >= 0) {
                const TmViewRow* sr = &g_vm.rows[g_vm.selected_row];
                if (sr->kind == TM_ROW_GROUP) {
                    int exp = g_vm.groups[sr->group_idx].is_expanded;
                    if ((wp == VK_RIGHT && !exp) || (wp == VK_LEFT && exp)) {
                        tm_model_toggle_expand(&g_vm, g_vm.selected_row);
                        tm_model_rebuild(&g_vm, &g_frame, g_procs, g_proc_cnt);
                        InvalidateRect(hwnd, NULL, FALSE);
                    }
                }
                return 0;
            }
            if (wp == VK_DOWN && g_tab == 0 && g_vm.row_count > 0) {
                int nr = g_vm.selected_row + 1;
                while (nr < g_vm.row_count && g_vm.rows[nr].kind == TM_ROW_SECTION) nr++;
                if (nr < g_vm.row_count) {
                    tm_model_select_row(&g_vm, nr, g_procs);
                    RECT cr; GetClientRect(hwnd, &cr);
                    int vis = (cr.bottom - sc(54) - g_list_y) / (g_row_h > 0 ? g_row_h : 28);
                    if (vis > 1 && nr >= g_vm.scroll_row + vis) g_vm.scroll_row = nr - vis + 1;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            if (wp == VK_UP && g_tab == 0 && g_vm.row_count > 0) {
                int nr = g_vm.selected_row - 1;
                while (nr >= 0 && g_vm.rows[nr].kind == TM_ROW_SECTION) nr--;
                if (nr >= 0) {
                    tm_model_select_row(&g_vm, nr, g_procs);
                    if (nr < g_vm.scroll_row) g_vm.scroll_row = nr;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            if (ctrl && wp == 'E') { export_snapshot_csv(); return 0; }
            if (ctrl && wp == 'C' && g_tab == 0) { exec_process_action(hwnd, IDC_ACT_COPY_ROW); return 0; }
            break;
        }

        case WM_CLOSE:
            if (g_has_tray) { hide_tm_window(); return 0; }
            g_pending_event = 5;
            return 0;

        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            paint_tm(hwnd);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ============================================================================
// Tray Icon Window & Public Blood FFI Surface
// ============================================================================

static void show_context_menu(HWND hwnd) {
    HMENU hm = CreatePopupMenu();
    if (!hm) return;
    AppendMenuW(hm, MF_STRING | MF_DISABLED | MF_GRAYED, IDM_HEADER, g_menu_header);
    AppendMenuW(hm, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hm, MF_STRING, IDM_OPEN_TM,     L"Open Task Manager");
    AppendMenuW(hm, MF_STRING, IDM_OPEN_SEARCH, L"Open Instant Search (Ctrl+Alt+Space)");
    AppendMenuW(hm, MF_STRING, IDM_SHOW_REPORT, L"Show Live Health Summary");
    AppendMenuW(hm, MF_STRING, IDM_OPEN_LOG,    L"Open Flight Recorder Log");
    AppendMenuW(hm, MF_STRING | (g_muted ? MF_CHECKED : 0), IDM_TOGGLE_MUTE, L"Mute Alerts (1 Hour)");
    AppendMenuW(hm, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hm, MF_STRING, IDM_EXIT,        L"Exit Task Manager");

    POINT pt; GetCursorPos(&pt); SetForegroundWindow(hwnd);
    UINT cmd = TrackPopupMenu(hm, TPM_RETURNCMD | TPM_NONOTIFY | TPM_BOTTOMALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(hm);
    if(cmd) SendMessageW(hwnd,WM_COMMAND,cmd,0);
}
static void tray_command(UINT cmd) {
    switch (cmd) {
        case IDM_OPEN_TM:     g_pending_event = 6; break;
        case IDM_SHOW_REPORT: g_pending_event = 1; break;
        case IDM_OPEN_SEARCH: g_pending_event = 2; break;
        case IDM_OPEN_LOG:    g_pending_event = 3; break;
        case IDM_TOGGLE_MUTE: g_pending_event = 4; break;
        case IDM_EXIT:        g_pending_event = 5; break;
        default: break;
    }
}

static UINT taskbar_created;
static LRESULT CALLBACK tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if(taskbar_created&&msg==taskbar_created&&g_has_tray&&g_nid.hWnd) {
        g_nid.uFlags=NIF_MESSAGE|NIF_TIP|NIF_ICON;
        Shell_NotifyIconW(NIM_ADD,&g_nid);
        return 0;
    }
    if(msg==WM_COMMAND&&!lp) { tray_command(LOWORD(wp));return 0; }
    if (msg == WM_TRAY_ICON) {
        UINT ev = LOWORD(lp);
        if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) { show_context_menu(hwnd); return 0; }
        if (ev == WM_LBUTTONDBLCLK) { g_pending_event = 6; return 0; }
    }
    if (msg == WM_ENDSESSION || msg == WM_CLOSE) { g_pending_event = 5; return 0; }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int32_t zrq_tray_init_ex(const char* inst, size_t inst_len, uint8_t show_ui, uint32_t refresh_ms, uint8_t no_tray) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (wcsstr(GetCommandLineW(), L"--no-etw") != NULL) zrq_probe_set_etw_enabled(0);
    tm_model_init(&g_vm);
    g_tm_refresh_ms = refresh_ms >= 250 ? refresh_ms : 1000;
    g_has_tray = no_tray ? 0 : 1;

    WCHAR wmut[160];
    if (inst && inst_len > 0 && inst_len < 80) {
        char ib[96]; memcpy(ib, inst, inst_len); ib[inst_len] = '\0';
        _snwprintf(wmut, 159, L"Local\\ZrqGovTraySingleInstance_%hs", ib);
    } else {
        wcscpy(wmut, L"Local\\ZrqGovTraySingleInstance");
    }
    g_mutex = CreateMutexW(NULL, FALSE, wmut);
    if (g_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(g_mutex); g_mutex = NULL;
        if (show_ui) {
            // A trial or named instance can be running alongside the desktop tray.
            HWND ex = NULL;
            while ((ex = FindWindowExW(NULL, ex, ZRQ_TM_CLASS, NULL)) != NULL) {
                if (!GetPropW(ex, wmut)) continue;
                PostMessageW(ex, WM_TM_ACTIVATE, 0, 0);
                break;
            }
        }
        return 1;
    }

    HINSTANCE hinst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc; memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = tray_wnd_proc; wc.hInstance = hinst; wc.lpszClassName = ZRQ_TRAY_CLASS;
    RegisterClassExW(&wc);
    g_tray_hwnd = CreateWindowExW(0, ZRQ_TRAY_CLASS, L"Task Manager", 0, 0, 0, 0, 0, NULL, NULL, hinst, NULL);
    if (!g_tray_hwnd) return -2;

    if (g_has_tray) {
        g_icons[0] = create_status_dot_icon(GetRValue(wb.ok), GetGValue(wb.ok), GetBValue(wb.ok));
        g_icons[1] = create_status_dot_icon(GetRValue(wb.warn), GetGValue(wb.warn), GetBValue(wb.warn));
        g_icons[2] = create_status_dot_icon(GetRValue(wb.error), GetGValue(wb.error), GetBValue(wb.error));
        memset(&g_nid, 0, sizeof(g_nid));
        g_nid.cbSize = sizeof(g_nid); g_nid.hWnd = g_tray_hwnd; g_nid.uID = 1;
        g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; g_nid.uCallbackMessage = WM_TRAY_ICON;
        g_nid.hIcon = g_icons[0];
        wcsncpy(g_nid.szTip, L"Task Manager", 127);
        taskbar_created=RegisterWindowMessageW(L"TaskbarCreated");
        Shell_NotifyIconW(NIM_ADD, &g_nid);
    }

    WNDCLASSEXW twc; memset(&twc, 0, sizeof(twc));
    twc.cbSize = sizeof(twc); twc.style = CS_DBLCLKS; twc.lpfnWndProc = tm_wnd_proc;
    twc.hInstance = hinst; twc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
    twc.lpszClassName = ZRQ_TM_CLASS;
    wb_class_icons(&twc);
    RegisterClassExW(&twc);

    g_tm_hwnd = CreateWindowExW(
        0, ZRQ_TM_CLASS, L"Task Manager",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1120, 700,
        NULL, NULL, hinst, NULL
    );
    if (g_tm_hwnd) {
        SetPropW(g_tm_hwnd, wmut, (HANDLE)1);
        g_dpi=wb_fit_dpi(g_tm_hwnd,GetDpiForWindow(g_tm_hwnd),1080,540,700);
        BOOL dark = wb.dark; DWORD corner = DWMWCP_ROUND;
        DwmSetWindowAttribute(g_tm_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        DwmSetWindowAttribute(g_tm_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
        g_br_bg    = CreateSolidBrush(wb.bg);
        g_br_card  = CreateSolidBrush(wb.surface);
        g_br_card2 = CreateSolidBrush(wb.surface);
        g_br_inp   = CreateSolidBrush(wb.panel);
        g_filter_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            sc(880), sc(48), sc(210), sc(24), g_tm_hwnd, (HMENU)(intptr_t)ID_TM_FILTER_EDIT, hinst, NULL);
        SendMessageW(g_filter_edit, EM_SETCUEBANNER, TRUE, (LPARAM)L"Filter apps, .exe, or PID...");
        recreate_tm_fonts();
        if (show_ui) show_tm_window();
    }
    return 0;
}

void zrq_tray_show_tm(void) { show_tm_window(); }

#include "flight_log.h"

uint64_t zrq_tray_sample_flight_json(uint8_t* dst, size_t cap, uint32_t max_procs) {
    // Zero double-sampling when visible; ultra-low-overhead hidden Flight Recorder (no GPU PDH/TCP/Windows!)
    if (!g_tm_visible || g_frame.ts_ms == 0) {
        zrq_probe_capture_full_ex(&g_frame, g_procs, ZRQ_MAX_PROCS, 0);
        g_proc_cnt = (int)g_frame.proc_count_actual;
    }
    static uint64_t consumed;
    if((g_tm_visible&&g_tm_paused)||consumed==g_frame.ts_ms) return 0;
    consumed=g_frame.ts_ms;
    if(skip_pause_gap) { g_frame.tick_gap_ms=0;skip_pause_gap=0; }
    // Select witnesses before CPU ranking discards quiet disk/memory outliers.
    ZrqProcInfo selected[48];
    unsigned n=0;
    uint64_t peak[7]={0};
    int best[7]={0};
    for(int i=0;i<g_proc_cnt;i++) {
        const ZrqProcInfo *p=&g_procs[i];
        if(!p->pid) continue;
        uint64_t values[]={p->cpu_permille,p->priv_bytes,p->disk_r_bps+p->disk_w_bps,p->handles,p->gpu_util_permille,p->gpu_vram_bytes,p->page_faults_ps};
        for(unsigned k=0;k<7;k++) if(values[k]>peak[k]) { peak[k]=values[k];best[k]=i; }
    }
    for(unsigned k=0;k<7;k++) if(peak[k]) {
        const ZrqProcInfo *p=&g_procs[best[k]];
        for(int hop=0;hop<5;hop++) {
            unsigned j=0;
            while(j<n&&selected[j].pid!=p->pid) j++;
            if(j==n) selected[n++]=*p;
            int i=0;
            while(i<g_proc_cnt&&g_procs[i].pid!=p->ppid) i++;
            if(!p->ppid||i==g_proc_cnt||g_procs[i].create_time>p->create_time) break;
            p=&g_procs[i];
        }
    }
    return zrq_probe_format_frame_json(&g_frame,selected,n,dst,cap,n);
}

void zrq_tray_push_flight_line(const char* line, size_t len) {
    if (!line || len == 0) return;
    size_t cp = len < sizeof(g_flight_lines[0]) - 1 ? len : sizeof(g_flight_lines[0]) - 1;
    memcpy(g_flight_lines[g_flight_head], line, cp);
    g_flight_lines[g_flight_head][cp] = '\0';
    g_flight_head = (g_flight_head + 1) % MAX_FLIGHT_LINES;
    if (g_flight_cnt < MAX_FLIGHT_LINES) g_flight_cnt++;
    if (g_tm_visible && g_tab == 4) InvalidateRect(g_tm_hwnd, NULL, FALSE);
}

int32_t zrq_tray_update(
    uint8_t severity, uint8_t muted,
    const char* header, size_t header_len,
    const char* tooltip, size_t tip_len,
    const char* alert_title, size_t title_len,
    const char* alert_body, size_t body_len
) {
    if (!g_tray_hwnd || !g_has_tray) return 0;
    g_muted = muted;
    int idx = severity >= 2 ? 2 : (severity == 1 ? 1 : 0);
    g_nid.hIcon = g_icons[idx];
    g_nid.uFlags = NIF_ICON | NIF_TIP;
    if (header && header_len > 0) {
        int n = MultiByteToWideChar(CP_UTF8, 0, header, (int)header_len, g_menu_header, 127);
        g_menu_header[n > 0 ? n : 0] = L'\0';
    }
    if (tooltip && tip_len > 0) {
        int n = MultiByteToWideChar(CP_UTF8, 0, tooltip, (int)tip_len, g_nid.szTip, 127);
        g_nid.szTip[n > 0 ? n : 0] = L'\0';
    }
    if (alert_title && title_len > 0 && alert_body && body_len > 0) {
        g_nid.uFlags |= NIF_INFO;
        g_nid.dwInfoFlags = (severity >= 2) ? NIIF_ERROR : NIIF_WARNING;
        int nt = MultiByteToWideChar(CP_UTF8, 0, alert_title, (int)title_len, g_nid.szInfoTitle, 63);
        g_nid.szInfoTitle[nt > 0 ? nt : 0] = L'\0';
        int nb = MultiByteToWideChar(CP_UTF8, 0, alert_body, (int)body_len, g_nid.szInfo, 255);
        g_nid.szInfo[nb > 0 ? nb : 0] = L'\0';
    }
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    return 0;
}

int32_t zrq_tray_poll_event(uint32_t wait_ms) {
    uint64_t deadline = GetTickCount64() + (uint64_t)wait_ms;
    while (1) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return 5;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (g_pending_event != 0) { int ev = g_pending_event; g_pending_event = 0; return ev; }
        uint64_t now = GetTickCount64();
        if (now >= deadline) return 0;
        MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)(deadline - now), QS_ALLINPUT);
    }
}

void zrq_tray_show_box(const char* title, size_t tlen, const char* body, size_t blen) {
    WCHAR wt[128] = L"Task Manager", wb[2048] = L"";
    if (title && tlen > 0) { int n = MultiByteToWideChar(CP_UTF8, 0, title, (int)tlen, wt, 127); wt[n > 0 ? n : 0] = L'\0'; }
    if (body && blen > 0) { int n = MultiByteToWideChar(CP_UTF8, 0, body, (int)blen, wb, 2047); wb[n > 0 ? n : 0] = L'\0'; }
    MessageBoxW(NULL, wb, wt, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
}

void zrq_tray_shell_open(const char* target, size_t tlen, const char* params, size_t plen) {
    WCHAR wt[1024] = L"", wp[512] = L"";
    if (!target || tlen == 0) return;
    int nt = MultiByteToWideChar(CP_UTF8, 0, target, (int)tlen, wt, 1023);
    if (nt <= 0) return;
    wt[nt] = L'\0';
    const WCHAR* p_arg = NULL;
    if (params && plen > 0) { int np = MultiByteToWideChar(CP_UTF8, 0, params, (int)plen, wp, 511); if (np > 0) { wp[np] = L'\0'; p_arg = wp; } }
    if(p_arg&&!wcscmp(p_arg,L"--show")) {
        WCHAR desktop[256]; DWORD bytes;
        if(GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,desktop,sizeof(desktop),&bytes)&&
            _wcsicmp(desktop,L"Default")) p_arg=L"--preview";
        WCHAR path[1024];
        DWORD n=GetModuleFileNameW(NULL,path,1024);
        WCHAR *base=n&&n<1000?wcsrchr(path,'\\'):NULL;
        if(base) {
            wcscpy(base+1,L"zrq-ui.exe");
            if(GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES) wcscpy(wt,path);
        }
    }
    if((INT_PTR)ShellExecuteW(NULL,L"open",wt,p_arg,NULL,SW_SHOWNORMAL)<=32)
        MessageBoxW(NULL,L"Could not open the requested item. Check the installation.",L"Task Manager",MB_ICONWARNING);
}

void zrq_tray_shutdown(void) {
    zrq_probe_release_ui_queries();
    free_icon_cache();
    if (g_tm_hwnd) { KillTimer(g_tm_hwnd, ID_TM_REFRESH); DestroyWindow(g_tm_hwnd); g_tm_hwnd = NULL; }
    if (g_back_dc)  { DeleteDC(g_back_dc); g_back_dc = NULL; }
    if (g_back_bmp) { DeleteObject(g_back_bmp); g_back_bmp = NULL; }
    if (g_f_hdr) DeleteObject(g_f_hdr); if (g_f_tot) DeleteObject(g_f_tot); if (g_f_ui) DeleteObject(g_f_ui);
    if(tm_icons) DeleteObject(tm_icons);
    if (g_f_bold) DeleteObject(g_f_bold); if (g_f_num) DeleteObject(g_f_num); if (g_f_small) DeleteObject(g_f_small);
    if (g_br_bg) DeleteObject(g_br_bg); if (g_br_card) DeleteObject(g_br_card);
    if (g_br_card2) DeleteObject(g_br_card2); if (g_br_inp) DeleteObject(g_br_inp);
    if (g_tray_hwnd) {
        if (g_has_tray) Shell_NotifyIconW(NIM_DELETE, &g_nid);
        DestroyWindow(g_tray_hwnd); g_tray_hwnd = NULL;
    }
    for (int i = 0; i < 3; ++i) if (g_icons[i]) { DestroyIcon(g_icons[i]); g_icons[i] = NULL; }
    if (g_mutex) { CloseHandle(g_mutex); g_mutex = NULL; }
}
