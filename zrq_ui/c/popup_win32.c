#include "../../wb_native/c/theme.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _CRT_SECURE_NO_WARNINGS
#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup")
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include "zrq_proto.h"
#include "search_catalog.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

#define ZRQ_UI_CLASS      L"ZrqFindPopupClass"
#define ZRQ_UI_MUTEX      L"Local\\ZrqFindPopupSingleInstance"
#define ZRQ_HOTKEY_ID     1
#define ZRQ_EDIT_ID       101
#define ZRQ_TIMER_PREVIEW 201
#define ZRQ_COPYDATA_SHOW 0x5A525131u
#define MAX_UI_ITEMS      128
#define REQ_KIND_RUN_CMD   20
#define REQ_KIND_KILL_PROC 21
#define MAX_QUERY_HIST     32

// Context menu command IDs
#define IDM_OPEN          4001
#define IDM_RUN_ADMIN     4002
#define IDM_REVEAL        4003
#define IDM_SCOPE_FOLDER  4004
#define IDM_DU_FOLDER     4005
#define IDM_COPY_PATH     4006
#define IDM_COPY_FOLDER   4007
#define IDM_PROPERTIES    4008
#define IDM_REMOVE_RECENT 4009

// Settings view clickable hit IDs
#define SET_HIT_RECENT    1
#define SET_HIT_PREVIEW   2
#define SET_HIT_CALC      5
#define SET_HIT_SYSTEM    6
#define SET_HIT_CLEAR_HIS 7
#define SET_HIT_WIN_SET   8
#define SET_HIT_TASKMGR   9
#define SET_HIT_THEME    30
#define SET_HIT_CLOSE     10

typedef struct {
    char     path[4096];
    char     display[780];
    char     subtext[4096];
    char     snippet[192];
    char     meta_str[64];
    char     calc_raw[128];
    uint64_t size;
    uint32_t mtime;
    uint8_t  kind;         // REQ_KIND_*
    int      recent_idx;   // >= 0 when representing an item in g_recent[]
} UiRow;

typedef struct {
    RECT rc;
    int  id;
} HitBox;

static HWND    g_hwnd = NULL;
static HWND    g_edit = NULL;
static WNDPROC g_orig_edit_proc = NULL;
static HFONT   g_font_input = NULL;
static HFONT   g_font_title = NULL;
static HFONT   g_font_sub = NULL;
static HFONT   g_font_badge = NULL;
static HFONT   g_font_mono = NULL;
static HFONT   g_font_hdr = NULL;
static HBRUSH  g_br_bg = NULL;
static HBRUSH  g_br_input = NULL;
static int     g_dpi = 96;

static ReqSearchSettings g_settings;
static ReqCatalogEntry *g_catalog, *pending_catalog;
static HANDLE catalog_worker;
static RECT preview_open, preview_actions;

// Transfer the complete table only after the shell worker exits.
static DWORD WINAPI load_apps(void *buffer) {
    HRESULT hr=CoInitializeEx(NULL,COINIT_APARTMENTTHREADED);
    int count=req_catalog_load(buffer,REQ_MAX_CATALOG);
    if(SUCCEEDED(hr)) CoUninitialize();
    return (DWORD)count;
}

static void refresh_apps(HWND hwnd) {
    if(catalog_worker) return;
    pending_catalog=calloc(REQ_MAX_CATALOG,sizeof(*pending_catalog));
    if(!pending_catalog) return;
    catalog_worker=CreateThread(NULL,0,load_apps,pending_catalog,0,NULL);
    if(catalog_worker) SetTimer(hwnd,7310,100,NULL);
    else { free(pending_catalog); pending_catalog=NULL; }
}
static int               g_catalog_count = 0;
static ReqRecentItem     g_recent[REQ_MAX_RECENT];
static int               g_recent_count = 0;

static char    g_scope[512] = "";
static char    g_status_text[360] = "Type to search apps, settings, files, math, or du:";
static char    g_section_hdr[96] = "Recent searches";
static UiRow   g_rows[MAX_UI_ITEMS];
static int     g_row_count = 0;
static int     g_selected = 0;
static int     g_scroll = 0;
static int     g_in_du_mode = 0;
static int     g_showing_recent = 0;
static int     g_visible = 0;
static int     g_preview_mode = 0;
static int     g_settings_open = 0;
static int     g_in_context_menu = 0;
static uint8_t g_sort_override = 0; // 0=Rel, 1=Size, 2=Date, 3=Name
static int     g_active_cat = REQ_CAT_ALL;

// Live service status cache (for Settings panel & empty state)
static int      g_svc_online = 0;
static uint64_t g_svc_entries = 0;
static uint64_t g_svc_usn = 0;
static int      g_svc_ready = 0;

// In-session query recall (`Alt+Up` / `Alt+Down`)
static char     g_qhist[MAX_QUERY_HIST][256];
static int      g_qhist_cnt = 0;
static int      g_qhist_pos = -1;

static void record_query_history(const char* q) {
    if (!q || !q[0]) return;
    if (g_qhist_cnt > 0 && strcmp(g_qhist[g_qhist_cnt - 1], q) == 0) { g_qhist_pos = g_qhist_cnt; return; }
    if (g_qhist_cnt < MAX_QUERY_HIST) {
        snprintf(g_qhist[g_qhist_cnt++], 256, "%s", q);
    } else {
        memmove(g_qhist[0], g_qhist[1], (MAX_QUERY_HIST - 1) * 256);
        snprintf(g_qhist[MAX_QUERY_HIST - 1], 256, "%s", q);
    }
    g_qhist_pos = g_qhist_cnt;
}

// Rich preview state
static char           g_prev_key[4096] = "";
static ReqRichPreview g_rich_prev;

// Dynamic clickable hitboxes recalculated on paint
static RECT   g_cat_rects[5];
static RECT   g_btn_sort_rc, hidden_button;
static int include_hidden;
#include "../../zrq_find_svc/c/exclusions.h"
static char exclusion_bytes[32769];
static SearchExclusions exclusions;
static ReqVisibility visibility;

static int omit_path(const char *path) {
    return excluded_path(&exclusions,path) || (!include_hidden && req_path_hidden(&visibility,path));
}
static RECT   g_btn_prev_rc;
static RECT   g_btn_gear_rc;
static RECT   g_btn_clear_rec_rc;
static HitBox g_set_hits[16];
static int    g_set_hit_count = 0;

static uint8_t g_resp_buf[ZRQ_MAX_RESP_BYTES];

static inline int sc(int px) { return MulDiv(px, g_dpi, 96); }

static void to_lower_copy(const char* src, char* dst, size_t cap) {
    size_t i = 0;
    for (; src[i] && i + 1 < cap; ++i) {
        char c = src[i];
        dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    dst[i] = '\0';
}

static void fmt_size(uint64_t b, char* out, size_t cap) {
    const uint64_t KB = 1024ULL, MB = KB * 1024, GB = MB * 1024, TB = GB * 1024;
    if (b >= TB) snprintf(out, cap, "%.1f TB", (double)b / (double)TB);
    else if (b >= GB) snprintf(out, cap, "%.1f GB", (double)b / (double)GB);
    else if (b >= MB) snprintf(out, cap, "%.1f MB", (double)b / (double)MB);
    else if (b >= KB) snprintf(out, cap, "%.1f KB", (double)b / (double)KB);
    else if (b > 0) snprintf(out, cap, "%llu B", (unsigned long long)b);
    else snprintf(out, cap, "0 B");
}

static void fmt_mtime(uint32_t mt, char* out, size_t cap) {
    if (mt == 0) { out[0] = '\0'; return; }
    time_t tt = (time_t)mt;
    struct tm tmv;
    if (localtime_s(&tmv, &tt) == 0) {
        snprintf(out, cap, "%04d-%02d-%02d %02d:%02d",
            tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min);
    } else {
        out[0] = '\0';
    }
}

static uint64_t parse_size_c(const char* s) {
    uint64_t base = 0;
    const char* p = s;
    while (*p >= '0' && *p <= '9') { base = base * 10 + (uint64_t)(*p - '0'); p++; }
    if (p == s) return 0;
    char u = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p;
    if (u == 'k') return base * 1024ULL;
    if (u == 'm') return base * 1024ULL * 1024ULL;
    if (u == 'g') return base * 1024ULL * 1024ULL * 1024ULL;
    if (u == 't') return base * 1024ULL * 1024ULL * 1024ULL * 1024ULL;
    return base;
}

static uint32_t parse_dm_c(const char* s) {
    time_t now = time(NULL);
    if (now <= 0) return 0;
    if (_stricmp(s, "today") == 0) return (uint32_t)(now > 86400 ? now - 86400 : 1);
    if (_stricmp(s, "week") == 0 || _stricmp(s, "7d") == 0) return (uint32_t)(now > 7 * 86400 ? now - 7 * 86400 : 1);
    if (_stricmp(s, "month") == 0 || _stricmp(s, "30d") == 0) return (uint32_t)(now > 30 * 86400 ? now - 30 * 86400 : 1);
    uint64_t v = 0;
    const char* p = s;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (uint64_t)(*p - '0'); p++; }
    if (v == 0) return 0;
    char u = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : (*p ? *p : 'd');
    uint64_t span = (u == 'm') ? v * 60 : ((u == 'h') ? v * 3600 : ((u == 'w') ? v * 7 * 86400 : v * 86400));
    return (uint32_t)((uint64_t)now > span ? (uint64_t)now - span : 1);
}

static void split_path_display(const char* full, char* disp, size_t dcap, char* parent, size_t pcap) {
    const char* last = strrchr(full, '\\');
    if (last && last[1] != '\0') {
        snprintf(disp, dcap, "%s", last + 1);
        size_t plen = (size_t)(last - full);
        if (plen == 2 && full[1] == ':') plen = 3;
        if (plen >= pcap) plen = pcap - 1;
        memcpy(parent, full, plen);
        parent[plen] = '\0';
    } else {
        snprintf(disp, dcap, "%s", full);
        parent[0] = '\0';
    }
}

static int is_fs_path(const char* p) {
    if (!p || strlen(p) < 3) return 0;
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' && p[2] == '\\') return 1;
    if (p[0] == '\\' && p[1] == '\\') return 1;
    return 0;
}

static int can_run_as_admin(const UiRow* r) {
    if (!r || !r->path[0]) return 0;
    if (r->kind == REQ_KIND_URL || r->kind == REQ_KIND_CALC || r->kind == REQ_KIND_SETTING) return 0;
    if (_strnicmp(r->path, "shell:", 6) == 0 || _strnicmp(r->path, "ms-settings:", 12) == 0) return 0;
    const char* dot = strrchr(r->path, '.');
    if (!dot) return 0;
    return (_stricmp(dot, ".exe") == 0 || _stricmp(dot, ".lnk") == 0 || _stricmp(dot, ".bat") == 0 ||
            _stricmp(dot, ".cmd") == 0 || _stricmp(dot, ".ps1") == 0 || _stricmp(dot, ".msc") == 0 ||
            _stricmp(dot, ".msi") == 0);
}

static void poll_svc_status(void) {
    uint8_t req[1] = { ZRQ_OP_STATUS };
    uint32_t rlen = 0;
    if (zrq_pipe_transact(req, 1, g_resp_buf, sizeof(g_resp_buf), &rlen) == 0 && rlen >= 67 && g_resp_buf[0] == ZRQ_ST_OK) {
        g_svc_online = 1;
        g_svc_entries = zrq_get_u64(g_resp_buf + 9);
        g_svc_usn = zrq_get_u64(g_resp_buf + 49);
        g_svc_ready = g_resp_buf[65] != 0;
    } else {
        g_svc_online = 0;
    }
}

static void launch_requiem_taskmgr(void) {
    WCHAR exe_dir[MAX_PATH] = { 0 };
    GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
    WCHAR* slash = wcsrchr(exe_dir, L'\\');
    if (slash) *(slash + 1) = L'\0';
    WCHAR cand[MAX_PATH + 32];
    _snwprintf(cand, MAX_PATH + 31, L"%szrq-gov-tray.exe", exe_dir);
    cand[MAX_PATH + 31] = L'\0';
    if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) {
        ShellExecuteW(NULL, L"open", cand, L"--show", NULL, SW_SHOWNORMAL);
        return;
    }
    WCHAR la[MAX_PATH];
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH) > 0) {
        _snwprintf(cand, MAX_PATH + 31, L"%s\\Programs\\ZeroRequiem\\bin\\zrq-gov-tray.exe", la);
        cand[MAX_PATH + 31] = L'\0';
        if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) {
            ShellExecuteW(NULL, L"open", cand, L"--show", NULL, SW_SHOWNORMAL);
            return;
        }
    }
    ShellExecuteW(NULL, L"open", L"taskmgr.exe", NULL, NULL, SW_SHOWNORMAL);
}

// ============================================================================
// Rich Preview Loader (Debounced, Bounded, Thumbnails + IPropertyStore + OOXML)
// ============================================================================

static void refresh_preview_now(void) {
    if (!g_settings.show_preview || g_settings_open || g_row_count <= 0 || g_selected < 0 || g_selected >= g_row_count) {
        g_prev_key[0] = '\0';
        req_rich_preview_free(&g_rich_prev);
        return;
    }
    const UiRow* r = &g_rows[g_selected];
    if (strcmp(g_prev_key, r->path) == 0 && r->path[0] != '\0') return;
    snprintf(g_prev_key, sizeof(g_prev_key), "%s", r->path);
    req_rich_preview_free(&g_rich_prev);

    if (r->kind == REQ_KIND_CALC) {
        snprintf(g_rich_prev.meta_lines, sizeof(g_rich_prev.meta_lines), "Inline Calculator\nRaw value: %s", r->calc_raw);
        snprintf(g_rich_prev.text_body, sizeof(g_rich_prev.text_body),
            "Result: %s\n\nPress Enter or Ctrl+C to copy %s to the clipboard.\n\nSupports: + - * / %% ^ ()  0x hex  0b bin\nFunctions: sqrt abs sin cos tan log ln floor ceil round pi e",
            r->display, r->calc_raw);
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    if (r->kind == REQ_KIND_URL) {
        snprintf(g_rich_prev.meta_lines, sizeof(g_rich_prev.meta_lines), "Default Browser Launch\n%s", r->subtext);
        snprintf(g_rich_prev.text_body, sizeof(g_rich_prev.text_body),
            "URL:\n%s\n\nPress Enter to open in your system default browser.",
            r->path);
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    if (r->kind == REQ_KIND_APP || r->kind == REQ_KIND_SETTING || r->kind == REQ_KIND_SYSTEM || r->kind == REQ_KIND_CMD) {
        const char* kind_lbl = (r->kind == REQ_KIND_SETTING) ? "Windows Settings" :
                               (r->kind == REQ_KIND_SYSTEM)  ? "System Tool / Virtual Folder" :
                               (r->kind == REQ_KIND_CMD)     ? "Direct Command / Path" : "Application";
        snprintf(g_rich_prev.meta_lines, sizeof(g_rich_prev.meta_lines), "%s\n%s", kind_lbl, r->subtext);
        snprintf(g_rich_prev.text_body, sizeof(g_rich_prev.text_body),
            "Target:\n%s\n\nEnter: Launch\nRight-click: Actions%s\nCtrl+C: Copy launch target",
            r->path, can_run_as_admin(r) ? " (incl. Run as administrator)" : "");
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
    if (r->kind == REQ_KIND_DIR || r->kind == REQ_KIND_DU_DIR) {
        char sz[32], mt[32]; fmt_size(r->size, sz, sizeof(sz)); fmt_mtime(r->mtime, mt, sizeof(mt));
        snprintf(g_rich_prev.meta_lines, sizeof(g_rich_prev.meta_lines), "Folder%s%s%s%s",
            r->size > 0 ? " · " : "", r->size > 0 ? sz : "", mt[0] ? " · " : "", mt);
        snprintf(g_rich_prev.text_body, sizeof(g_rich_prev.text_body),
            "Path:\n%s\n\nEnter: %s\nTab: Search inside this folder\nCtrl+Enter: Reveal in File Explorer\nRight-click: Disk usage (du:), Properties",
            r->path, g_in_du_mode ? "Drill down disk usage" : "Open folder");
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }

    // For files: try ZrqFindSvc v2 permission-checked preview first to pass bounded text into req_rich_preview_load
    char svc_text[4096] = "";
    int svc_is_bin = 0;
    uint64_t svc_sz = r->size;
    uint32_t svc_mt = r->mtime;
    size_t plen = strlen(r->path);
    if (plen > 0 && plen < 4096) {
        uint8_t req[4100];
        req[0] = ZRQ_OP_PREVIEW; req[1] = 0; zrq_put_u16(req + 2, (uint16_t)plen);
        memcpy(req + 4, r->path, plen);
        uint32_t rlen = 0;
        if (zrq_pipe_transact(req, (uint32_t)(4 + plen), g_resp_buf, sizeof(g_resp_buf), &rlen) == 0 && rlen >= 20 && g_resp_buf[0] == ZRQ_ST_OK) {
            svc_is_bin = g_resp_buf[1] != 0;
            svc_sz = zrq_get_u64(g_resp_buf + 2);
            svc_mt = zrq_get_u32(g_resp_buf + 10);
            uint16_t slen = zrq_get_u16(g_resp_buf + 18);
            if (20u + slen <= rlen && slen > 0) {
                size_t cp = slen < sizeof(svc_text) - 1 ? slen : sizeof(svc_text) - 1;
                memcpy(svc_text, g_resp_buf + 20, cp);
                svc_text[cp] = '\0';
            }
        }
    }

    req_rich_preview_load(r->path, r->kind, sc(260), sc(175),
        svc_text[0] ? svc_text : NULL, svc_is_bin, svc_sz, svc_mt, &g_rich_prev);

    if (g_rich_prev.file_size > 0 || g_rich_prev.mtime_unix > 0) {
        char szs[32], mts[32], hdr[128];
        fmt_size(g_rich_prev.file_size, szs, sizeof(szs));
        fmt_mtime(g_rich_prev.mtime_unix ? g_rich_prev.mtime_unix : r->mtime, mts, sizeof(mts));
        snprintf(hdr, sizeof(hdr), "%s%s%s%s%s",
            szs, mts[0] ? " · " : "", mts,
            g_rich_prev.thumb_bmp ? " · Thumbnail" : "",
            (g_rich_prev.is_binary && !g_rich_prev.text_body[0]) ? " · Binary" : "");
        if (g_rich_prev.meta_lines[0]) {
            char merged[512];
            snprintf(merged, sizeof(merged), "%s\n%s", hdr, g_rich_prev.meta_lines);
            snprintf(g_rich_prev.meta_lines, sizeof(g_rich_prev.meta_lines), "%s", merged);
        } else {
            snprintf(g_rich_prev.meta_lines, sizeof(g_rich_prev.meta_lines), "%s", hdr);
        }
    }

    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void schedule_preview(void) {
    if (!g_settings.show_preview || g_settings_open) return;
    KillTimer(g_hwnd, ZRQ_TIMER_PREVIEW);
    SetTimer(g_hwnd, ZRQ_TIMER_PREVIEW, 45, NULL);
}

// ============================================================================
// Empty-Query Landing View (Recent Searches OR Curated Quick Launch)
// ============================================================================

static void populate_empty_landing(void) {
    g_showing_recent = 0;
    poll_svc_status();

    if (g_settings.show_recent && g_recent_count > 0) {
        g_showing_recent = 1;
        snprintf(g_section_hdr, sizeof(g_section_hdr), "Recent searches");
        for (int i = 0; i < g_recent_count && g_row_count < MAX_UI_ITEMS; ++i) {
            const ReqRecentItem* it = &g_recent[i];
            if((it->kind==REQ_KIND_FILE||it->kind==REQ_KIND_DIR)&&omit_path(it->target)) continue;
            if (g_active_cat == REQ_CAT_APPS && it->kind != REQ_KIND_APP) continue;
            if (g_active_cat == REQ_CAT_FILES && it->kind != REQ_KIND_FILE) continue;
            if (g_active_cat == REQ_CAT_FOLDERS && it->kind != REQ_KIND_DIR) continue;
            if (g_active_cat == REQ_CAT_SETTINGS && it->kind != REQ_KIND_SETTING && it->kind != REQ_KIND_SYSTEM) continue;
            UiRow* r = &g_rows[g_row_count++];
            memset(r, 0, sizeof(*r));
            snprintf(r->display, sizeof(r->display), "%s", it->display);
            snprintf(r->path, sizeof(r->path), "%s", it->target);
            snprintf(r->subtext, sizeof(r->subtext), "%s", it->subtext[0] ? it->subtext : it->target);
            r->kind = it->kind;
            r->recent_idx = i;
            req_fmt_relative_time(it->last_used_unix, r->meta_str, sizeof(r->meta_str));
        }
    } else {
        // Curated helpful starter items when history is empty (or filtered by category)
        snprintf(g_section_hdr, sizeof(g_section_hdr),
            g_active_cat == REQ_CAT_SETTINGS ? "Windows Settings & System" :
            g_active_cat == REQ_CAT_APPS     ? "Installed Apps" : "Quick launch");
        if (g_active_cat == REQ_CAT_APPS || g_active_cat == REQ_CAT_SETTINGS) {
            for (int i = 0; i < g_catalog_count && g_row_count < 30; ++i) {
                const ReqCatalogEntry* e = &g_catalog[i];
                if (g_active_cat == REQ_CAT_APPS && e->kind != REQ_KIND_APP) continue;
                if (g_active_cat == REQ_CAT_SETTINGS && e->kind != REQ_KIND_SETTING && e->kind != REQ_KIND_SYSTEM) continue;
                if (e->kind == REQ_KIND_SYSTEM && !g_settings.show_system_tools) continue;
                UiRow* r = &g_rows[g_row_count++];
                memset(r, 0, sizeof(*r));
                snprintf(r->display, sizeof(r->display), "%s", e->name);
                snprintf(r->path, sizeof(r->path), "%s", e->target);
                snprintf(r->subtext, sizeof(r->subtext), "%s", e->subtitle);
                r->kind = e->kind;
                r->recent_idx = -1;
                snprintf(r->meta_str, sizeof(r->meta_str), "%s", e->subtitle);
            }
        } else {
            static const char* kQuick[] = {
                "Task Manager",
                "Recycle Bin",
                "Downloads",
                "This PC",
                "Settings: Display",
                "Settings: Sound & Audio",
                "Settings: Installed Apps",
                "Settings: Network & Internet",
                "Settings: Bluetooth & Devices",
                "Control Panel",
            };
            for (size_t k = 0; k < sizeof(kQuick) / sizeof(kQuick[0]) && g_row_count < MAX_UI_ITEMS; ++k) {
                for (int i = 0; i < g_catalog_count; ++i) {
                    if (_stricmp(g_catalog[i].name, kQuick[k]) == 0) {
                        if (g_catalog[i].kind == REQ_KIND_SYSTEM && !g_settings.show_system_tools) break;
                        UiRow* r = &g_rows[g_row_count++];
                        memset(r, 0, sizeof(*r));
                        snprintf(r->display, sizeof(r->display), "%s", g_catalog[i].name);
                        snprintf(r->path, sizeof(r->path), "%s", g_catalog[i].target);
                        snprintf(r->subtext, sizeof(r->subtext), "%s", g_catalog[i].subtitle);
                        r->kind = g_catalog[i].kind;
                        r->recent_idx = -1;
                        snprintf(r->meta_str, sizeof(r->meta_str), "%s", g_catalog[i].subtitle);
                        break;
                    }
                }
            }
        }
    }

    snprintf(g_status_text,sizeof(g_status_text),"%s    ·    %s    ·    Ctrl+, for settings",
        g_svc_online?(g_svc_ready?"This PC":"Indexing files"):"File index offline",
        catalog_worker?"Loading installed apps…":"Enter to open    ·    Right-click for more options");
    schedule_preview();
    InvalidateRect(g_hwnd, NULL, FALSE);
}

// ============================================================================
// Live Query Execution (Calc + URL/Path + Catalog + ZrqFindSvc v2/v1)
// ============================================================================

typedef struct {
    int idx;
    int score;
} CatHit;

static int cmp_cat_hit(const void* a, const void* b) {
    const CatHit* ca = (const CatHit*)a;
    const CatHit* cb = (const CatHit*)b;
    if (cb->score != ca->score) return cb->score - ca->score;
    return _stricmp(g_catalog[ca->idx].name, g_catalog[cb->idx].name);
}

static void invalid_query(void) {
    g_selected=g_row_count=0;
    strcpy(g_status_text,"Query too long or invalid. Use up to 8 terms (127 bytes each), 8 extensions (23 each) and one text filter.");
    schedule_preview();InvalidateRect(g_hwnd,NULL,FALSE);
}
static void run_live_query(void) {
    if(GetWindowTextLengthW(g_edit)>510) { invalid_query();return; }
    WCHAR wtext[512];
    int wlen = GetWindowTextW(g_edit, wtext, 511);
    wtext[wlen < 0 ? 0 : wlen] = L'\0';
    char qtext[1024];
    int ulen = WideCharToMultiByte(CP_UTF8, 0, wtext, -1, qtext, sizeof(qtext) - 1, NULL, NULL);
    if (ulen<=0) { invalid_query();return; }

    char* p = qtext;
    while (*p == ' ' || *p == '\t') p++;
    size_t len = strlen(p);
    while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) p[--len] = '\0';

    int rule_bytes=load_exclusions(&exclusions,exclusion_bytes);
    visibility.parent[0]=0;
    g_row_count = 0;
    g_selected = 0;
    g_scroll = 0;
    g_in_du_mode = 0;
    g_showing_recent = 0;
    g_prev_key[0] = '\0';

    // 1. `du:` Disk Usage drill-down
    if (len >= 3 && (p[0] == 'd' || p[0] == 'D') && (p[1] == 'u' || p[1] == 'U') && p[2] == ':') {
        g_in_du_mode = 1;
        snprintf(g_section_hdr, sizeof(g_section_hdr), "Disk usage");
        const char* target = p + 3;
        while (*target == ' ') target++;
        size_t tlen = strlen(target);
        uint8_t req[1024];
        req[0] = ZRQ_OP_DU; req[1] = 0; zrq_put_u16(req + 2, 40); zrq_put_u16(req + 4, (uint16_t)tlen);
        if (tlen > 0) memcpy(req + 6, target, tlen);
        uint32_t rlen = 0;
        if (zrq_pipe_transact(req, (uint32_t)(6 + tlen), g_resp_buf, sizeof(g_resp_buf), &rlen) == 0 && rlen >= 37 && g_resp_buf[0] == ZRQ_ST_OK) {
            uint64_t tot_b = zrq_get_u64(g_resp_buf + 1);
            uint64_t tot_f = zrq_get_u64(g_resp_buf + 9);
            uint64_t us = zrq_get_u64(g_resp_buf + 25);
            uint32_t cnt = zrq_get_u32(g_resp_buf + 33);
            uint32_t pos = 37;
            for (uint32_t i = 0; i < cnt && g_row_count < MAX_UI_ITEMS; ++i) {
                if (pos + 27 > rlen) break;
                uint64_t b = zrq_get_u64(g_resp_buf + pos);
                uint64_t files = zrq_get_u64(g_resp_buf + pos + 8);
                uint8_t is_dir = g_resp_buf[pos + 24];
                uint16_t plen = zrq_get_u16(g_resp_buf + pos + 25);
                pos += 27;
                if (pos + plen > rlen) break;
                UiRow* r = &g_rows[g_row_count++];
                memset(r, 0, sizeof(*r));
                size_t cp = plen < sizeof(r->path) - 1 ? plen : sizeof(r->path) - 1;
                memcpy(r->path, g_resp_buf + pos, cp); r->path[cp] = '\0'; pos += plen;
                if(cp!=plen || omit_path(r->path)) { g_row_count--; continue; }
                r->size = b; r->kind = is_dir ? REQ_KIND_DU_DIR : REQ_KIND_DU_FILE;
                r->recent_idx = -1;
                char sz[32]; fmt_size(b, sz, sizeof(sz));
                uint64_t pct = tot_b > 0 ? (b * 100ULL) / tot_b : 0;
                snprintf(r->meta_str, sizeof(r->meta_str), "%s (%llu%%)", sz, (unsigned long long)pct);
                char parent_tmp[1024];
                split_path_display(r->path, r->display, sizeof(r->display), parent_tmp, sizeof(parent_tmp));
                snprintf(r->subtext, sizeof(r->subtext), "%s  ·  %llu files", r->path, (unsigned long long)files);
            }
            char tot_s[32]; fmt_size(tot_b, tot_s, sizeof(tot_s));
            snprintf(g_status_text, sizeof(g_status_text), "Disk Usage %s: %s across %llu files in %.1f ms (Enter drills down)",
                tlen > 0 ? target : "All Drives", tot_s, (unsigned long long)tot_f, (double)us / 1000.0);
        } else {
            snprintf(g_status_text, sizeof(g_status_text), "Index service unavailable or access denied");
        }
        schedule_preview();
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }

    // 1b. `run: <cmd>` or `> <cmd>` direct non-elevated command launch
    if ((len >= 4 && _strnicmp(p, "run:", 4) == 0) || (len >= 2 && p[0] == '>' && p[1] == ' ')) {
        const char* cmd = (p[0] == '>') ? (p + 2) : (p + 4);
        while (*cmd == ' ') cmd++;
        snprintf(g_section_hdr, sizeof(g_section_hdr), "Run command (standard user)");
        if (*cmd) {
            UiRow* r = &g_rows[g_row_count++];
            memset(r, 0, sizeof(*r));
            snprintf(r->path, sizeof(r->path), "%s", cmd);
            snprintf(r->display, sizeof(r->display), "Run: %s", cmd);
            snprintf(r->subtext, sizeof(r->subtext), "Launch directly via ShellExecuteW (non-elevated)");
            snprintf(r->meta_str, sizeof(r->meta_str), "Command");
            r->kind = REQ_KIND_RUN_CMD;
            r->recent_idx = -1;
            snprintf(g_status_text, sizeof(g_status_text), "Press Enter to launch '%s' as standard user", cmd);
        } else {
            snprintf(g_status_text, sizeof(g_status_text), "Type a command after run: (e.g. run: wt or run: notepad)");
        }
        schedule_preview();
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }

    // 1c. `kill <name>` — safe user-owned process terminator (identity-verified PID+CreateTime, never touches elevated/system procs!)
    if (len >= 5 && _strnicmp(p, "kill ", 5) == 0) {
        const char* pat = p + 5;
        while (*pat == ' ') pat++;
        char pat_lo[128] = "";
        to_lower_copy(pat, pat_lo, sizeof(pat_lo));
        snprintf(g_section_hdr, sizeof(g_section_hdr), "End user-owned process");
        DWORD self_pid = GetCurrentProcessId();
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe; pe.dwSize = sizeof(pe);
            if (Process32FirstW(snap, &pe)) {
                do {
                    if (g_row_count >= 24) break;
                    if (pe.th32ProcessID <= 4 || pe.th32ProcessID == self_pid) continue;
                    char nm[260] = "", nmlo[260] = "";
                    WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, nm, sizeof(nm) - 1, NULL, NULL);
                    to_lower_copy(nm, nmlo, sizeof(nmlo));
                    if (pat_lo[0] && strstr(nmlo, pat_lo) == NULL) continue;
                    HANDLE hp = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                    if (!hp) continue; // Fail-closed: skip protected/elevated processes
                    FILETIME ct, et, kt, ut;
                    uint64_t ctime = 0;
                    if (GetProcessTimes(hp, &ct, &et, &kt, &ut)) {
                        ctime = ((uint64_t)ct.dwHighDateTime << 32) | (uint64_t)ct.dwLowDateTime;
                    }
                    CloseHandle(hp);
                    UiRow* r = &g_rows[g_row_count++];
                    memset(r, 0, sizeof(*r));
                    snprintf(r->path, sizeof(r->path), "%s", nm);
                    snprintf(r->display, sizeof(r->display), "End %s  (PID %lu)", nm, (unsigned long)pe.th32ProcessID);
                    snprintf(r->subtext, sizeof(r->subtext), "User-owned process · verified PID+CreateTime identity check before termination");
                    snprintf(r->meta_str, sizeof(r->meta_str), "PID %lu", (unsigned long)pe.th32ProcessID);
                    r->size = ctime;
                    r->mtime = (uint32_t)pe.th32ProcessID;
                    r->kind = REQ_KIND_KILL_PROC;
                    r->recent_idx = -1;
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
        }
        snprintf(g_status_text, sizeof(g_status_text), "%d user-owned process(es) matching '%s' · Enter ends selected PID safely", g_row_count, pat);
        schedule_preview();
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }

    // 2. Empty query without scope -> Recent searches / Quick launch landing
    if (len == 0 && g_scope[0] == '\0') {
        populate_empty_landing();
        return;
    }

    snprintf(g_section_hdr, sizeof(g_section_hdr), "Results");

    // 3. Inline Calculator (top row when valid math expression)
    if (g_settings.show_calculator && g_scope[0] == '\0' && g_active_cat == REQ_CAT_ALL) {
        char pretty[128], raw[128];
        if (req_eval_math(p, pretty, sizeof(pretty), raw, sizeof(raw))) {
            UiRow* r = &g_rows[g_row_count++];
            memset(r, 0, sizeof(*r));
            snprintf(r->display, sizeof(r->display), "%s", pretty);
            snprintf(r->path, sizeof(r->path), "%s", raw);
            snprintf(r->calc_raw, sizeof(r->calc_raw), "%s", raw);
            snprintf(r->subtext, sizeof(r->subtext), "Calculator · %s · Enter copies result", p);
            snprintf(r->meta_str, sizeof(r->meta_str), "Calculator");
            r->kind = REQ_KIND_CALC;
            r->recent_idx = -1;
        }
    }

    // 4. Direct URL or existing full path launch
    if (g_scope[0] == '\0' && g_active_cat == REQ_CAT_ALL && g_row_count < MAX_UI_ITEMS) {
        if (req_looks_like_url(p)) {
            UiRow* r = &g_rows[g_row_count++];
            memset(r, 0, sizeof(*r));
            if (_strnicmp(p,"ms-settings:",12)==0 || _strnicmp(p, "http://", 7) == 0 || _strnicmp(p, "https://", 8) == 0)
                snprintf(r->path, sizeof(r->path), "%s", p);
            else
                snprintf(r->path, sizeof(r->path), "https://%s", p);
            snprintf(r->display, sizeof(r->display), "%s", p);
            snprintf(r->subtext, sizeof(r->subtext), "Open URL in default browser");
            snprintf(r->meta_str, sizeof(r->meta_str), "URL");
            r->kind = _strnicmp(p,"ms-settings:",12)==0 ? REQ_KIND_SETTING : REQ_KIND_URL;
            r->recent_idx = -1;
        } else if (is_fs_path(p)) {
            WCHAR wp[1024];
            if (MultiByteToWideChar(CP_UTF8, 0, p, -1, wp, 1023) > 0) {
                DWORD attr = GetFileAttributesW(wp);
                if (attr != INVALID_FILE_ATTRIBUTES && !omit_path(p)) {
                    UiRow* r = &g_rows[g_row_count++];
                    memset(r, 0, sizeof(*r));
                    snprintf(r->path, sizeof(r->path), "%s", p);
                    split_path_display(p, r->display, sizeof(r->display), r->subtext, sizeof(r->subtext));
                    r->kind = (attr & FILE_ATTRIBUTE_DIRECTORY) ? REQ_KIND_DIR : REQ_KIND_FILE;
                    r->recent_idx = -1;
                    snprintf(r->meta_str, sizeof(r->meta_str), "%s", r->kind == REQ_KIND_DIR ? "Direct Folder" : "Direct File");
                }
            }
        }
    }

    // 5. Parse rich v2 query DSL
    uint8_t drive = 0;
    uint8_t qflags = ZRQ_QFLAG_BOOST_APPS;
    uint8_t sort_mode = g_sort_override;
    uint64_t min_size = 0, max_size = 0;
    uint32_t min_mtime = 0;
    int apps_only = (g_active_cat == REQ_CAT_APPS);
    int settings_only = (g_active_cat == REQ_CAT_SETTINGS);
    if (g_active_cat == REQ_CAT_FILES) qflags |= ZRQ_QFLAG_FILES_ONLY;
    if (g_active_cat == REQ_CAT_FOLDERS) qflags |= ZRQ_QFLAG_DIRS_ONLY;

    char ext[208] = "", content[128] = "", toks_tab[512] = "", query_for_cat[256] = "";
    int n_toks = 0;

    char copy[1024];
    snprintf(copy, sizeof(copy), "%s", p);
    char* tok = strtok(copy, " \t");
    while (tok) {
        size_t tl = strlen(tok);
        if (tl == 2 && tok[1] == ':' && ((tok[0] >= 'A' && tok[0] <= 'Z') || (tok[0] >= 'a' && tok[0] <= 'z'))) {
            drive = (uint8_t)tok[0];
        } else if (tl > 5 && _strnicmp(tok, "text:", 5) == 0) {
            if(*content||tl-5>=sizeof(content)) { invalid_query();return; }
            snprintf(content, sizeof(content), "%s", tok + 5);
        } else if (tl > 2 && tok[0]=='*' && tok[1]=='.') {
            if(*ext||!strlen(tok + 2)||strlen(tok + 2)>=sizeof(ext)) { invalid_query();return; }
            snprintf(ext, sizeof(ext), "%s", tok + 2);
        } else if (tl > 4 && _strnicmp(tok, "ext:", 4) == 0) {
            const char* e = tok + 4; if (*e == '.') e++;
            if(*ext||!strlen(e)||strlen(e)>=sizeof(ext)) { invalid_query();return; }
            snprintf(ext, sizeof(ext), "%s", e);
        } else if (tl > 8 && _strnicmp(tok, "content:", 8) == 0) {
            if(*content||tl-8>=sizeof(content)) { invalid_query();return; }
            snprintf(content, sizeof(content), "%s", tok + 8);
        } else if (tl > 3 && _strnicmp(tok, "in:", 3) == 0) {
            if(*content||tl-3>=sizeof(content)) { invalid_query();return; }
            snprintf(content, sizeof(content), "%s", tok + 3);
        } else if (tl > 3 && _strnicmp(tok, "dm:", 3) == 0) {
            min_mtime = parse_dm_c(tok + 3);
        } else if (tl > 5 && _strnicmp(tok, "sort:", 5) == 0) {
            if (_stricmp(tok + 5, "size") == 0) sort_mode = ZRQ_SORT_SIZE_DESC;
            else if (_stricmp(tok + 5, "date") == 0 || _stricmp(tok + 5, "modified") == 0) sort_mode = ZRQ_SORT_DATE_DESC;
            else if (_stricmp(tok + 5, "name") == 0) sort_mode = ZRQ_SORT_NAME_ASC;
            else if (_stricmp(tok + 5, "path") == 0) sort_mode = ZRQ_SORT_PATH_ASC;
            else sort_mode = ZRQ_SORT_RELEVANCE;
        } else if (_stricmp(tok, "dir:") == 0 || _stricmp(tok, "folder:") == 0) {
            qflags |= ZRQ_QFLAG_DIRS_ONLY;
        } else if (_stricmp(tok, "file:") == 0) {
            qflags |= ZRQ_QFLAG_FILES_ONLY;
        } else if (_stricmp(tok, "app:") == 0 || _stricmp(tok, "apps:") == 0) {
            apps_only = 1;
        } else if (_stricmp(tok, "set:") == 0 || _stricmp(tok, "settings:") == 0) {
            settings_only = 1;
        } else if (tl > 1 && tok[0] == '>' && parse_size_c(tok + 1) > 0) {
            min_size = parse_size_c(tok + 1);
        } else if (tl > 1 && tok[0] == '<' && parse_size_c(tok + 1) > 0) {
            max_size = parse_size_c(tok + 1);
        } else {
            if(n_toks>=8||tl>=128||strlen(toks_tab)+tl+1>=sizeof(toks_tab)) { invalid_query();return; }
            if (query_for_cat[0] != '\0') strncat(query_for_cat, " ", sizeof(query_for_cat) - strlen(query_for_cat) - 1);
            strncat(query_for_cat, tok, sizeof(query_for_cat) - strlen(query_for_cat) - 1);
            if (toks_tab[0] != '\0') strncat(toks_tab, "\t", sizeof(toks_tab) - strlen(toks_tab) - 1);
            strncat(toks_tab, tok, sizeof(toks_tab) - strlen(toks_tab) - 1);
            n_toks++;
        }
        tok = strtok(NULL, " \t");
    }

    if(*ext) {
        int count=0;
        for(char *x=ext;;) {
            size_t n=strcspn(x,",;");
            if(++count>8||!n||n>=24) { invalid_query();return; }
            if(!x[n]) break;
            x+=n+1;
        }
    }
    char qcat_lo[256];
    to_lower_copy(query_for_cat, qcat_lo, sizeof(qcat_lo));

    // 6. Scored Catalog Matches (MSIX/UWP Apps + Start Menu + 85+ Settings + 40 System Tools)
    int allow_cat = (apps_only || settings_only ||
        (n_toks >= 1 && drive == 0 && ext[0] == '\0' && content[0] == '\0' && min_size == 0 && min_mtime == 0 &&
         g_scope[0] == '\0' && (qflags & (ZRQ_QFLAG_DIRS_ONLY | ZRQ_QFLAG_FILES_ONLY)) == 0));

    if (allow_cat) {
        CatHit hits[REQ_MAX_CATALOG];
        int nhits = 0;
        for (int i = 0; i < g_catalog_count; ++i) {
            const ReqCatalogEntry* e = &g_catalog[i];
            if (e->kind == REQ_KIND_SYSTEM && !g_settings.show_system_tools) continue;
            if (apps_only && e->kind != REQ_KIND_APP) continue;
            if (settings_only && e->kind != REQ_KIND_SETTING && e->kind != REQ_KIND_SYSTEM) continue;
            int sc_val = qcat_lo[0] ? req_catalog_match_score(e, qcat_lo) : 10;
            if (sc_val > 0) {
                hits[nhits].idx = i;
                hits[nhits].score = sc_val;
                nhits++;
            }
        }
        if (nhits > 1) qsort(hits, (size_t)nhits, sizeof(CatHit), cmp_cat_hit);
        int max_cat_show = (apps_only || settings_only) ? 48 : 6;
        for (int k = 0; k < nhits && k < max_cat_show && g_row_count < MAX_UI_ITEMS - 1; ++k) {
            const ReqCatalogEntry* e = &g_catalog[hits[k].idx];
            UiRow* r = &g_rows[g_row_count++];
            memset(r, 0, sizeof(*r));
            snprintf(r->path, sizeof(r->path), "%s", e->target);
            snprintf(r->display, sizeof(r->display), "%s", e->name);
            snprintf(r->subtext, sizeof(r->subtext), "%s", e->subtitle);
            snprintf(r->meta_str, sizeof(r->meta_str), "%s",
                e->kind == REQ_KIND_SETTING ? "Settings" : (e->kind == REQ_KIND_SYSTEM ? "System" : "App"));
            r->kind = e->kind;
            r->recent_idx = -1;
        }
        if (apps_only || settings_only) {
            snprintf(g_status_text, sizeof(g_status_text), "%d matching %s (out of %d catalog entries)",
                g_row_count, settings_only ? "settings & system tools" : "apps", g_catalog_count);
            schedule_preview();
            InvalidateRect(g_hwnd, NULL, FALSE);
            return;
        }
    }

    // 7. Live ZrqFindSvc v2 query (`ZRQ_OP_QUERY_V2`) with v1 fallback (`ZRQ_OP_QUERY`)
    uint16_t slen = (uint16_t)strlen(g_scope);
    uint16_t elen = (uint16_t)strlen(ext);
    uint16_t tlen = (uint16_t)strlen(toks_tab);
    uint16_t clen = (uint16_t)strlen(content);
    uint8_t req[ZRQ_MAX_QUERY_BYTES];
    int got_v2 = 0;
    int max_file_rows = g_row_count+48<MAX_UI_ITEMS?g_row_count+48:MAX_UI_ITEMS;

    if (40u + slen + elen + tlen + clen <= sizeof(req)) {
        req[0] = ZRQ_OP_QUERY_V2;
        req[1] = drive; req[2] = qflags; req[3] = sort_mode;
        zrq_put_u16(req + 4, 48); zrq_put_u16(req + 6, 0);
        zrq_put_u16(req + 8, slen); zrq_put_u16(req + 10, elen);
        zrq_put_u16(req + 12, tlen); zrq_put_u16(req + 14, clen);
        zrq_put_u64(req + 16, min_size); zrq_put_u64(req + 24, max_size);
        zrq_put_u32(req + 32, min_mtime); zrq_put_u32(req + 36, 0);
        size_t pos = 40;
        if (slen) { memcpy(req + pos, g_scope, slen); pos += slen; }
        if (elen) { memcpy(req + pos, ext, elen); pos += elen; }
        if (tlen) { memcpy(req + pos, toks_tab, tlen); pos += tlen; }
        if (clen) { memcpy(req + pos, content, clen); pos += clen; }

        if(rule_bytes) {
            req[2]|=ZRQ_QFLAG_EXCLUSIONS;
            memcpy(req+pos,exclusion_bytes,rule_bytes);
            pos+=rule_bytes;
        }
        for(unsigned offset=0;offset<512 && g_row_count<max_file_rows;offset+=48) {
        zrq_put_u16(req+6,(uint16_t)offset);
        uint32_t rlen = 0;
        if (zrq_pipe_transact(req, (uint32_t)pos, g_resp_buf, sizeof(g_resp_buf), &rlen) == 0 && rlen >= 37 && g_resp_buf[0] == ZRQ_ST_OK) {
            got_v2 = 1;
            uint64_t total_entries = zrq_get_u64(g_resp_buf + 1);
            uint64_t us = zrq_get_u64(g_resp_buf + 17);
            uint32_t cnt = zrq_get_u32(g_resp_buf + 33);
            uint32_t rpos = 37;
            for (uint32_t i = 0; i < cnt && g_row_count < max_file_rows; ++i) {
                if (rpos + 25 > rlen) break;
                uint64_t sz = zrq_get_u64(g_resp_buf + rpos + 8);
                uint32_t mt = zrq_get_u32(g_resp_buf + rpos + 16);
                uint8_t is_dir = g_resp_buf[rpos + 20];
                uint16_t plen = zrq_get_u16(g_resp_buf + rpos + 21);
                uint16_t snlen = zrq_get_u16(g_resp_buf + rpos + 23);
                rpos += 25;
                if (rpos + plen + snlen > rlen) break;
                UiRow* r = &g_rows[g_row_count++];
                memset(r, 0, sizeof(*r));
                size_t cp = plen < sizeof(r->path) - 1 ? plen : sizeof(r->path) - 1;
                memcpy(r->path, g_resp_buf + rpos, cp); r->path[cp] = '\0'; rpos += plen;
                if (snlen > 0) {
                    size_t sc2 = snlen < sizeof(r->snippet) - 1 ? snlen : sizeof(r->snippet) - 1;
                    memcpy(r->snippet, g_resp_buf + rpos, sc2); r->snippet[sc2] = '\0';
                }
                rpos += snlen;
                if(cp!=plen || omit_path(r->path)) { g_row_count--; continue; }
                r->size = sz; r->mtime = mt; r->kind = is_dir ? REQ_KIND_DIR : REQ_KIND_FILE;
                r->recent_idx = -1;
                split_path_display(r->path, r->display, sizeof(r->display), r->subtext, sizeof(r->subtext));
                char szs[24] = "Folder", mts[24] = "";
                if (!is_dir) fmt_size(sz, szs, sizeof(szs));
                fmt_mtime(mt, mts, sizeof(mts));
                if (mts[0]) snprintf(r->meta_str, sizeof(r->meta_str), "%s · %.10s", szs, mts);
                else snprintf(r->meta_str, sizeof(r->meta_str), "%s", szs);
            }
            snprintf(g_status_text, sizeof(g_status_text),
                "%d visible results · %llu indexed entries · %.2f ms · Alt+P Preview",
                g_row_count,(unsigned long long)total_entries,(double)us/1000.0);
            if(clen) strcpy(g_status_text,"Partial text search · up to 256 candidates, 8 MiB per file, 2.5 s per page · UTF-8 or BOM UTF-16");
            if(cnt<48||clen) break;
        } else { got_v2=0;break; }
        }
    }
    if(!got_v2) strcpy(g_status_text,"Index query unavailable or rejected. Check the service and query limits.");
    else if(!g_row_count&&!clen) strcpy(g_status_text,"No visible results in the scanned candidates");
    schedule_preview();
    InvalidateRect(g_hwnd, NULL, FALSE);
}

// ============================================================================
// Layout, Show/Hide, Clipboard & Launch Actions
// ============================================================================

static int calc_list_top(void) {
    return g_scope[0] ? sc(118) : sc(96);
}

static void recreate_fonts_and_layout(void) {
    if (g_font_input) DeleteObject(g_font_input);
    if (g_font_title) DeleteObject(g_font_title);
    if (g_font_sub)   DeleteObject(g_font_sub);
    if (g_font_badge) DeleteObject(g_font_badge);
    if (g_font_mono)  DeleteObject(g_font_mono);
    if (g_font_hdr)   DeleteObject(g_font_hdr);

    g_font_input = CreateFontW(-sc(18), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_font_hdr   = CreateFontW(-sc(14), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_font_title = CreateFontW(-sc(15), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_font_sub   = CreateFontW(-sc(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_font_badge = CreateFontW(-sc(12), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_font_mono  = CreateFontW(-sc(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Cascadia Mono");

    if (g_edit && g_hwnd) {
        RECT rc; GetClientRect(g_hwnd, &rc);
        int W = rc.right - rc.left;
        int ew = W - sc(310);
        if (ew < sc(120)) ew = sc(120);
        SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_font_input, TRUE);
        MoveWindow(g_edit, sc(48), sc(21), ew, sc(26), TRUE);
        ShowWindow(g_edit, g_settings_open ? SW_HIDE : SW_SHOW);
    }
}

static int query_monitor_dpi(HMONITOR hmon) {
    typedef HRESULT (WINAPI *GetDpiForMonitorFn)(HMONITOR, int, UINT*, UINT*);
    static GetDpiForMonitorFn fn = NULL;
    static int tried = 0;
    if (!tried) {
        tried = 1;
        HMODULE shcore = LoadLibraryW(L"shcore.dll");
        if (shcore) fn = (GetDpiForMonitorFn)GetProcAddress(shcore, "GetDpiForMonitor");
    }
    UINT dx = 0, dy = 0;
    if (fn && hmon && SUCCEEDED(fn(hmon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx >= 96) {
        return (int)dx;
    }
    return g_dpi >= 96 ? g_dpi : 96;
}

static void resize_for_preview_state(void) {
    if (!g_hwnd) return;
    POINT pt; GetCursorPos(&pt);
    HMONITOR hmon = IsWindowVisible(g_hwnd)?MonitorFromWindow(g_hwnd,MONITOR_DEFAULTTONEAREST):MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi; mi.cbSize = sizeof(mi); GetMonitorInfoW(hmon, &mi);
    int mon_w = mi.rcWork.right - mi.rcWork.left;
    int mon_h = mi.rcWork.bottom - mi.rcWork.top;
    int raw_dpi = query_monitor_dpi(hmon);
    int fit_dpi = wb_layout_dpi(mon_w, mon_h, raw_dpi, g_settings.show_preview ? 960 : 720, 520);
    if (fit_dpi != g_dpi) {
        g_dpi = fit_dpi;
        req_icon_cache_clear();
    }
    int w = sc(g_settings.show_preview ? 1120 : 820);
    int h = sc(600);
    if (w > mon_w - sc(40)) w = mon_w - sc(40);
    if (h > mon_h - sc(40)) h = mon_h - sc(40);
    int x = mi.rcWork.left + (mon_w - w) / 2;
    int y = mi.rcWork.top + (mon_h - h) / 4;
    if (x < mi.rcWork.left + 8) x = mi.rcWork.left + 8;
    if (y < mi.rcWork.top + 8) y = mi.rcWork.top + 8;
    SetWindowPos(g_hwnd, HWND_TOPMOST, x, y, w, h, g_visible ? SWP_SHOWWINDOW : SWP_NOACTIVATE);
    recreate_fonts_and_layout();
}

static void show_popup(const char* scope_opt) {
    if(!g_visible) include_hidden=0;
    if (scope_opt) snprintf(g_scope, sizeof(g_scope), "%s", scope_opt);
    g_settings_open = 0;
    g_visible = 1;
    resize_for_preview_state();
    ShowWindow(g_edit, SW_SHOW);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_edit);
    SendMessageW(g_edit, EM_SETSEL, 0, -1);
    run_live_query();
}

static void hide_popup(void) {
    include_hidden=0;
    g_row_count=0;
    visibility.parent[0]=0;
    KillTimer(g_hwnd, ZRQ_TIMER_PREVIEW);
    g_settings_open = 0;
    if (g_preview_mode) {
        DestroyWindow(g_hwnd);
        return;
    }
    ShowWindow(g_hwnd, SW_HIDE);
    g_visible = 0;
}

static void copy_text_to_clipboard(const char* text, const char* label) {
    int wn = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (wn <= 0) return;
    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, (size_t)wn * sizeof(WCHAR));
    if (!hmem) return;
    WCHAR* dst = (WCHAR*)GlobalLock(hmem);
    if (dst) {
        MultiByteToWideChar(CP_UTF8, 0, text, -1, dst, wn);
        GlobalUnlock(hmem);
        if (OpenClipboard(g_hwnd)) {
            EmptyClipboard();
            SetClipboardData(CF_UNICODETEXT, hmem);
            CloseClipboard();
            snprintf(g_status_text, sizeof(g_status_text), "Copied %s: %s", label, text);
            InvalidateRect(g_hwnd, NULL, FALSE);
            return;
        }
    }
    GlobalFree(hmem);
}

static void open_row_action(int idx, int reveal_in_explorer, int run_as_admin) {
    if (idx < 0 || idx >= g_row_count) return;
    const UiRow* r = &g_rows[idx];

    if (r->kind == REQ_KIND_CALC) {
        copy_text_to_clipboard(r->calc_raw, "calculation");
        return;
    }

    if (r->kind == REQ_KIND_RUN_CMD) {
        WCHAR wline[1024] = L"", wfile[512] = L"", wargs[512] = L"";
        MultiByteToWideChar(CP_UTF8, 0, r->path, -1, wline, 1023);
        const WCHAR* s = wline;
        while (*s == L' ') s++;
        const WCHAR* sp = wcschr(s, L' ');
        if (sp) {
            size_t n = (size_t)(sp - s); if (n > 511) n = 511;
            wcsncpy(wfile, s, n); wfile[n] = L'\0';
            while (*sp == L' ') sp++;
            wcsncpy(wargs, sp, 511);
        } else {
            wcsncpy(wfile, s, 511);
        }
        if (!g_preview_mode) hide_popup();
        ShellExecuteW(NULL, L"open", wfile, wargs[0] ? wargs : NULL, NULL, SW_SHOWNORMAL);
        return;
    }

    if (r->kind == REQ_KIND_KILL_PROC) {
        DWORD pid = (DWORD)r->mtime;
        HANDLE hp = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!hp) {
            snprintf(g_status_text, sizeof(g_status_text), "Refused: PID %lu is no longer accessible or is protected", (unsigned long)pid);
            InvalidateRect(g_hwnd, NULL, FALSE);
            return;
        }
        FILETIME ct, et, kt, ut;
        uint64_t now_ct = 0;
        if (GetProcessTimes(hp, &ct, &et, &kt, &ut)) {
            now_ct = ((uint64_t)ct.dwHighDateTime << 32) | (uint64_t)ct.dwLowDateTime;
        }
        if (r->size != 0 && now_ct != r->size) {
            CloseHandle(hp);
            snprintf(g_status_text, sizeof(g_status_text), "Aborted: PID %lu identity changed (recycled PID rejected)", (unsigned long)pid);
            InvalidateRect(g_hwnd, NULL, FALSE);
            return;
        }
        BOOL ok = TerminateProcess(hp, 1);
        CloseHandle(hp);
        snprintf(g_status_text, sizeof(g_status_text), ok ? "Ended %s (PID %lu)" : "Failed to end PID %lu", r->path, (unsigned long)pid);
        run_live_query();
        return;
    }

    if (!reveal_in_explorer && !run_as_admin && g_in_du_mode && r->kind == REQ_KIND_DU_DIR) {
        char next_q[1060];
        snprintf(next_q, sizeof(next_q), "du:%s", r->path);
        WCHAR wq[1060]; MultiByteToWideChar(CP_UTF8, 0, next_q, -1, wq, 1059);
        SetWindowTextW(g_edit, wq);
        SendMessageW(g_edit, EM_SETSEL, (WPARAM)wcslen(wq), (LPARAM)wcslen(wq));
        run_live_query();
        return;
    }

    // Record to local Recent history (non-du, non-calc)
    if (!include_hidden && g_settings.show_recent && r->kind != REQ_KIND_URL && r->kind != REQ_KIND_DU_DIR && r->kind != REQ_KIND_DU_FILE) {
        req_history_record(g_recent, &g_recent_count, REQ_MAX_RECENT,
            r->display, r->path, r->subtext, r->kind);
    }

    WCHAR wpath[4096];
    if (MultiByteToWideChar(CP_UTF8, 0, r->path, -1, wpath, 4096) <= 0) return;

    if (!g_preview_mode) hide_popup();

    if (reveal_in_explorer && is_fs_path(r->path)) {
        PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(wpath);
        if (pidl) { SHOpenFolderAndSelectItems(pidl, 0, NULL, 0); ILFree(pidl); }
    } else if (strncmp(r->path, "zrq-arcade://", 13) == 0) {
        const char* gid = r->path + 13;
        WCHAR wgid[160] = L"", wargs[220] = L"", arc_exe[MAX_PATH + 32] = L"";
        MultiByteToWideChar(CP_UTF8, 0, gid, -1, wgid, 159);
        _snwprintf(wargs, 219, L"launch \"%ls\"", wgid);
        // Locate zrq-arcade.exe beside zrq-ui.exe or in the installed bin directory
        WCHAR self_p[MAX_PATH] = L"";
        if (GetModuleFileNameW(NULL, self_p, MAX_PATH - 1) > 0) {
            WCHAR* sl = wcsrchr(self_p, L'\\');
            if (sl) {
                *(sl + 1) = L'\0';
                _snwprintf(arc_exe, MAX_PATH + 31, L"%lszrq-arcade.exe", self_p);
            }
        }
        if (!arc_exe[0] || GetFileAttributesW(arc_exe) == INVALID_FILE_ATTRIBUTES) {
            WCHAR la[MAX_PATH] = L"";
            if (GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH - 1) > 0) {
                _snwprintf(arc_exe, MAX_PATH + 31, L"%ls\\Programs\\ZeroRequiem\\bin\\zrq-arcade.exe", la);
            }
        }
        if (GetFileAttributesW(arc_exe) != INVALID_FILE_ATTRIBUTES) {
            ShellExecuteW(NULL, L"open", arc_exe, wargs, NULL, SW_SHOWNORMAL);
        }
    } else if (run_as_admin && can_run_as_admin(r)) {
        ShellExecuteW(NULL, L"runas", wpath, NULL, NULL, SW_SHOWNORMAL);
    } else {
        const WCHAR* launch_args = (wcsstr(wpath, L"zrq-gov-tray.exe") != NULL) ? L"--show" : NULL;
        if((INT_PTR)ShellExecuteW(NULL,L"open",wpath,launch_args,NULL,SW_SHOWNORMAL)<=32)
            MessageBoxW(NULL,L"Windows could not open this item.",L"Search",MB_ICONWARNING);
        else if(!_wcsnicmp(wpath,L"ms-settings:",12)) wb_settings_notice();
    }
}

static void show_file_properties(const UiRow* r) {
    if (!r || !is_fs_path(r->path)) return;
    WCHAR wpath[4096];
    if (MultiByteToWideChar(CP_UTF8, 0, r->path, -1, wpath, 4096) <= 0) return;
    SHELLEXECUTEINFOW sei;
    memset(&sei, 0, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST;
    sei.hwnd = g_hwnd;
    sei.lpVerb = L"properties";
    sei.lpFile = wpath;
    sei.nShow = SW_SHOW;
    g_in_context_menu = 1;
    ShellExecuteExW(&sei);
    g_in_context_menu = 0;
}

static void show_row_context_menu(int idx, int screen_x, int screen_y) {
    if (idx < 0 || idx >= g_row_count) return;
    g_selected = idx;
    schedule_preview();
    InvalidateRect(g_hwnd, NULL, FALSE);
    UpdateWindow(g_hwnd);

    const UiRow* r = &g_rows[idx];
    HMENU hm = CreatePopupMenu();
    if (!hm) return;

    if (r->kind == REQ_KIND_CALC) {
        AppendMenuW(hm, MF_STRING, IDM_OPEN, L"Copy result\tEnter");
    } else {
        AppendMenuW(hm, MF_STRING, IDM_OPEN, L"Open\tEnter");
        if (can_run_as_admin(r)) {
            AppendMenuW(hm, MF_STRING, IDM_RUN_ADMIN, L"Run as administrator...");
        }
        if (is_fs_path(r->path)) {
            AppendMenuW(hm, MF_STRING, IDM_REVEAL, L"Open file location\tCtrl+Enter");
        }
        if (r->kind == REQ_KIND_DIR || r->kind == REQ_KIND_DU_DIR) {
            AppendMenuW(hm, MF_SEPARATOR, 0, NULL);
            AppendMenuW(hm, MF_STRING, IDM_SCOPE_FOLDER, L"Search inside folder\tTab");
            AppendMenuW(hm, MF_STRING, IDM_DU_FOLDER, L"Disk usage (du:) here");
        }
        AppendMenuW(hm, MF_SEPARATOR, 0, NULL);
        AppendMenuW(hm, MF_STRING, IDM_COPY_PATH,
            (r->kind == REQ_KIND_URL) ? L"Copy URL\tCtrl+C" : L"Copy full path\tCtrl+C");
        if (is_fs_path(r->path) && r->subtext[0]) {
            AppendMenuW(hm, MF_STRING, IDM_COPY_FOLDER, L"Copy parent folder\tCtrl+Shift+C");
        }
        if (is_fs_path(r->path)) {
            AppendMenuW(hm, MF_STRING, IDM_PROPERTIES, L"Properties\tAlt+Enter");
        }
        if (g_showing_recent && r->recent_idx >= 0) {
            AppendMenuW(hm, MF_SEPARATOR, 0, NULL);
            AppendMenuW(hm, MF_STRING, IDM_REMOVE_RECENT, L"Remove from recent");
        }
    }

    g_in_context_menu = 1;
    UINT cmd = (UINT)TrackPopupMenuEx(hm, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_TOPALIGN | TPM_LEFTALIGN,
        screen_x, screen_y, g_hwnd, NULL);
    g_in_context_menu = 0;
    DestroyMenu(hm);

    switch (cmd) {
        case IDM_OPEN:
            open_row_action(idx, 0, 0);
            break;
        case IDM_RUN_ADMIN:
            open_row_action(idx, 0, 1);
            break;
        case IDM_REVEAL:
            open_row_action(idx, 1, 0);
            break;
        case IDM_SCOPE_FOLDER:
            snprintf(g_scope, sizeof(g_scope), "%s", r->path);
            SetWindowTextW(g_edit, L"");
            run_live_query();
            break;
        case IDM_DU_FOLDER: {
            char duq[1060];
            snprintf(duq, sizeof(duq), "du:%s", r->path);
            WCHAR wq[1060]; MultiByteToWideChar(CP_UTF8, 0, duq, -1, wq, 1059);
            SetWindowTextW(g_edit, wq);
            run_live_query();
            break;
        }
        case IDM_COPY_PATH:
            copy_text_to_clipboard(r->path, r->kind == REQ_KIND_URL ? "URL" : "path");
            break;
        case IDM_COPY_FOLDER:
            copy_text_to_clipboard(r->subtext, "folder");
            break;
        case IDM_PROPERTIES:
            show_file_properties(r);
            break;
        case IDM_REMOVE_RECENT:
            if (r->recent_idx >= 0) {
                req_history_remove(g_recent, &g_recent_count, r->recent_idx);
                run_live_query();
            }
            break;
        default:
            break;
    }
}

static void toggle_settings_panel(void) {
    g_settings_open = !g_settings_open;
    if (g_settings_open) {
        poll_svc_status();
        ShowWindow(g_edit, SW_HIDE);
        SetFocus(g_hwnd);
    } else {
        ShowWindow(g_edit, SW_SHOW);
        SetFocus(g_edit);
        run_live_query();
    }
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static int visible_rows_count(RECT rc) {
    int list_top = calc_list_top();
    int list_bot = rc.bottom - sc(32);
    int row_h = sc(48);
    int n = (list_bot - list_top) / row_h;
    return n > 0 ? n : 1;
}

static void move_selection(int delta) {
    if (g_row_count <= 0) return;
    g_selected += delta;
    if (g_selected < 0) g_selected = 0;
    if (g_selected >= g_row_count) g_selected = g_row_count - 1;
    RECT rc; GetClientRect(g_hwnd, &rc);
    int vis = visible_rows_count(rc);
    if (g_selected < g_scroll) g_scroll = g_selected;
    if (g_selected >= g_scroll + vis) g_scroll = g_selected - vis + 1;
    schedule_preview();
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static LRESULT CALLBACK edit_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_SYSKEYDOWN) {
        if (wp == 'P') {
            g_settings.show_preview = !g_settings.show_preview;
            if(!req_settings_save(&g_settings)) {
                    g_settings.show_preview = !g_settings.show_preview;
                    MessageBoxW(g_hwnd,L"Could not save preferences. The change was undone.",L"Search",MB_ICONWARNING);
                }
            resize_for_preview_state();
            if (g_settings.show_preview) refresh_preview_now();
            InvalidateRect(g_hwnd, NULL, FALSE);
            return 0;
        }
        if (wp >= '1' && wp <= '5') {
            g_active_cat = (int)(wp - '1');
            run_live_query();
            return 0;
        }
        if (wp == VK_RETURN && g_row_count > 0 && g_selected < g_row_count) {
            show_file_properties(&g_rows[g_selected]);
            return 0;
        }
        if (wp == VK_UP && g_qhist_cnt > 0) {
            if (g_qhist_pos < 0 || g_qhist_pos > g_qhist_cnt) g_qhist_pos = g_qhist_cnt;
            if (g_qhist_pos > 0) g_qhist_pos--;
            WCHAR wh[256]; MultiByteToWideChar(CP_UTF8, 0, g_qhist[g_qhist_pos], -1, wh, 255);
            SetWindowTextW(hwnd, wh);
            SendMessageW(hwnd, EM_SETSEL, (WPARAM)wcslen(wh), (LPARAM)wcslen(wh));
            return 0;
        }
        if (wp == VK_DOWN && g_qhist_cnt > 0) {
            if (g_qhist_pos < g_qhist_cnt - 1) {
                g_qhist_pos++;
                WCHAR wh[256]; MultiByteToWideChar(CP_UTF8, 0, g_qhist[g_qhist_pos], -1, wh, 255);
                SetWindowTextW(hwnd, wh);
                SendMessageW(hwnd, EM_SETSEL, (WPARAM)wcslen(wh), (LPARAM)wcslen(wh));
            } else {
                g_qhist_pos = g_qhist_cnt;
                SetWindowTextW(hwnd, L"");
            }
            return 0;
        }
    }
    if (msg == WM_KEYDOWN) {
        int ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        int shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (ctrl && wp=='H') { include_hidden=!include_hidden; run_live_query(); return 0; }
        if (wp == VK_ESCAPE) { hide_popup(); return 0; }
        if (ctrl && wp == VK_OEM_COMMA) { toggle_settings_panel(); return 0; }
        if (wp == VK_DOWN || (ctrl && wp == 'J')) { move_selection(1); return 0; }
        if (wp == VK_UP || (ctrl && wp == 'K')) { move_selection(-1); return 0; }
        if (wp == VK_NEXT) { move_selection(6); return 0; }
        if (wp == VK_PRIOR) { move_selection(-6); return 0; }
        if (wp == VK_RETURN) {
            WCHAR wq[256] = L""; GetWindowTextW(hwnd, wq, 255);
            char q8[256] = ""; WideCharToMultiByte(CP_UTF8, 0, wq, -1, q8, 255, NULL, NULL);
            if (!include_hidden && q8[0]) record_query_history(q8);
            open_row_action(g_selected, ctrl, 0);
            return 0;
        }
        if (wp == VK_F5) {
            refresh_apps(g_hwnd);
            req_icon_cache_clear();
            run_live_query();
            return 0;
        }
        if ((shift && wp == VK_F10) || wp == VK_APPS) {
            if (g_row_count > 0 && g_selected < g_row_count) {
                RECT wr; GetWindowRect(g_hwnd, &wr);
                int row_y = calc_list_top() + (g_selected - g_scroll) * sc(48) + sc(24);
                show_row_context_menu(g_selected, wr.left + sc(160), wr.top + row_y);
            }
            return 0;
        }
        if (wp == VK_TAB && g_row_count > 0 && g_selected < g_row_count) {
            const UiRow* r = &g_rows[g_selected];
            if (r->kind == REQ_KIND_DIR || r->kind == REQ_KIND_DU_DIR) {
                snprintf(g_scope, sizeof(g_scope), "%s", r->path);
                SetWindowTextW(hwnd, L"");
                run_live_query();
                return 0;
            }
        }
        if (ctrl && wp >= '1' && wp <= '4') {
            g_sort_override = (uint8_t)(wp - '1');
            run_live_query();
            return 0;
        }
        if (ctrl && wp == 'C') {
            DWORD s = 0, e = 0;
            SendMessageW(hwnd, EM_GETSEL, (WPARAM)&s, (LPARAM)&e);
            if (s == e && g_row_count > 0) {
                if (shift && g_rows[g_selected].subtext[0]) copy_text_to_clipboard(g_rows[g_selected].subtext, "folder");
                else copy_text_to_clipboard(g_rows[g_selected].path, "path");
                return 0;
            }
        }
        if (wp == VK_BACK && g_scope[0] != '\0' && GetWindowTextLengthW(hwnd) == 0) {
            g_scope[0] = '\0';
            run_live_query();
            return 0;
        }
    }
    return CallWindowProcW(g_orig_edit_proc, hwnd, msg, wp, lp);
}

// ============================================================================
// GDI Drawing Helpers (Magnifier, Gear Icon, Pills, Toggle Switch, Settings View)
// ============================================================================

static void draw_round_box(HDC mem, RECT r, int rad, COLORREF fill, COLORREF border) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(mem, br), op = SelectObject(mem, pen);
    if(!wb.radius) rad=0;
    RoundRect(mem, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(mem, ob); SelectObject(mem, op);
    DeleteObject(br); DeleteObject(pen);
}

static void draw_round_box_fill(HDC mem, RECT r, int rad, COLORREF top, COLORREF bottom, COLORREF border) {
    wb_fill_vertical(mem,&r,rad,top,bottom);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ op = SelectObject(mem, pen), ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
    RoundRect(mem, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(mem, op); SelectObject(mem, ob); DeleteObject(pen);
}

static void draw_magnifier(HDC mem, int cx, int cy, int r, COLORREF col) {
    HPEN pen = CreatePen(PS_SOLID, sc(2) > 1 ? sc(2) : 2, col);
    HGDIOBJ op = SelectObject(mem, pen);
    HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
    Ellipse(mem, cx - r, cy - r, cx + r, cy + r);
    MoveToEx(mem, cx + (r * 7) / 10, cy + (r * 7) / 10, NULL);
    LineTo(mem, cx + r + sc(4), cy + r + sc(4));
    SelectObject(mem, op); SelectObject(mem, ob);
    DeleteObject(pen);
}

static void draw_gear_glyph(HDC mem, int cx, int cy, COLORREF col) {
    HPEN pen = CreatePen(PS_SOLID, sc(2) > 1 ? sc(2) : 2, col);
    HGDIOBJ op = SelectObject(mem, pen);
    HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
    int r_out = sc(6), r_in = sc(3);
    Ellipse(mem, cx - r_out, cy - r_out, cx + r_out, cy + r_out);
    Ellipse(mem, cx - r_in, cy - r_in, cx + r_in, cy + r_in);
    // 4 cardinal + 4 diagonal teeth
    int d1 = r_out, d2 = r_out + sc(2);
    MoveToEx(mem, cx, cy - d1, NULL); LineTo(mem, cx, cy - d2);
    MoveToEx(mem, cx, cy + d1, NULL); LineTo(mem, cx, cy + d2);
    MoveToEx(mem, cx - d1, cy, NULL); LineTo(mem, cx - d2, cy);
    MoveToEx(mem, cx + d1, cy, NULL); LineTo(mem, cx + d2, cy);
    int diag1 = (d1 * 7) / 10, diag2 = (d2 * 8) / 10;
    MoveToEx(mem, cx - diag1, cy - diag1, NULL); LineTo(mem, cx - diag2, cy - diag2);
    MoveToEx(mem, cx + diag1, cy - diag1, NULL); LineTo(mem, cx + diag2, cy - diag2);
    MoveToEx(mem, cx - diag1, cy + diag1, NULL); LineTo(mem, cx - diag2, cy + diag2);
    MoveToEx(mem, cx + diag1, cy + diag1, NULL); LineTo(mem, cx + diag2, cy + diag2);
    SelectObject(mem, op); SelectObject(mem, ob);
    DeleteObject(pen);
}

static void draw_toggle_pill(HDC mem, RECT r, int on) {
    if (on) wb_gloss_box(mem, &r, sc(12), wb.accent_hi, wb.accent_lo, wb.accent);
    else draw_round_box(mem, r, sc(12), wb.panel, wb.border_control);
    int h = r.bottom - r.top;
    int knob = h - sc(6);
    int kx = on ? (r.right - knob - sc(3)) : (r.left + sc(3));
    int ky = r.top + sc(3);
    HBRUSH kbr = CreateSolidBrush(on?wb.on_accent:wb.text);
    HPEN kpen = CreatePen(PS_SOLID, 1, on?wb.on_accent:wb.text);
    HGDIOBJ ob = SelectObject(mem, kbr), op = SelectObject(mem, kpen);
    Ellipse(mem, kx, ky, kx + knob, ky + knob);
    SelectObject(mem, ob); SelectObject(mem, op);
    DeleteObject(kbr); DeleteObject(kpen);
}

static void paint_settings_panel(HDC mem, int W, int H) {
    g_set_hit_count = 0;

    // Header
    RECT hdr = { sc(24), sc(18), W - sc(130), sc(48) };
    SelectObject(mem, g_font_hdr);
    SetTextColor(mem, wb.text);
    DrawTextW(mem, L"Search Settings", -1, &hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    RECT sub = { sc(24), sc(44), W - sc(130), sc(64) };
    SelectObject(mem, g_font_sub);
    SetTextColor(mem, wb.muted);
    DrawTextW(mem, L"Local-only configuration · No cloud sync · No telemetry · Saved locally for this account",
        -1, &sub, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    RECT close_rc = { W - sc(114), sc(20), W - sc(24), sc(48) };
    draw_round_box(mem, close_rc, sc(6), wb.panel, wb.border_control);
    SelectObject(mem, g_font_badge);
    SetTextColor(mem, wb.text);
    DrawTextW(mem, L"Done (Esc)", -1, &close_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    g_set_hits[g_set_hit_count++] = (HitBox){ close_rc, SET_HIT_CLOSE };

    // Toggle rows
    static const struct { const WCHAR* title; const WCHAR* desc; int id; } kRows[] = {
        { L"Show Recent Searches",         L"Display recently launched apps, settings & files with timestamps on empty query", SET_HIT_RECENT },
        { L"Show Preview Pane (Alt+P)",    L"Live Shell thumbnails, EXIF/audio/doc properties, .docx/.xlsx/.pptx & UTF-8 text preview", SET_HIT_PREVIEW },
        { L"Inline Calculator",            L"Evaluate arithmetic, hex/binary, and math expressions (1920*1080, sqrt(144))", SET_HIT_CALC },
        { L"System Tools & Virtual Folders", L"Include Recycle Bin, Control Panel, Device Manager, Game Bar, Disk Management, etc.", SET_HIT_SYSTEM },
    };

    int y = sc(78);
    int row_h = sc(54);
    for (size_t i = 0; i < sizeof(kRows)/sizeof(*kRows); ++i) {
        RECT card = { sc(24), y, W - sc(24), y + row_h - sc(6) };
        draw_round_box_fill(mem, card, sc(8), wb.panel_top, wb.panel_bottom, wb.border_subtle);

        RECT tr = { card.left + sc(16), card.top + sc(6), card.right - sc(140), card.top + sc(26) };
        SelectObject(mem, g_font_title);
        SetTextColor(mem, wb.text);
        DrawTextW(mem, kRows[i].title, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        RECT dr = { card.left + sc(16), card.top + sc(26), card.right - sc(140), card.bottom - sc(4) };
        SelectObject(mem, g_font_sub);
        SetTextColor(mem, wb.muted);
        DrawTextW(mem, kRows[i].desc, -1, &dr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        {
            int val = (kRows[i].id == SET_HIT_RECENT)  ? g_settings.show_recent :
                      (kRows[i].id == SET_HIT_PREVIEW) ? g_settings.show_preview :
                      (kRows[i].id == SET_HIT_CALC)    ? g_settings.show_calculator :
                                                         g_settings.show_system_tools;
            RECT tg = { card.right - sc(64), card.top + sc(13), card.right - sc(16), card.top + sc(35) };
            draw_toggle_pill(mem, tg, val);
            g_set_hits[g_set_hit_count++] = (HitBox){ card, kRows[i].id };
        }
        y += row_h;
    }

    // Action buttons strip
    y += sc(8);
    int bx = sc(24);
    int bw1 = sc(160), bw2 = sc(160), bw3 = sc(125), bh = sc(34);

    RECT b1 = { bx, y, bx + bw1, y + bh };
    draw_round_box(mem, b1, sc(6), wb.raised, wb.border_control);
    char clbl[64]; snprintf(clbl, sizeof(clbl), "Clear history (%d)", g_recent_count);
    WCHAR wclbl[64]; MultiByteToWideChar(CP_UTF8, 0, clbl, -1, wclbl, 63);
    SelectObject(mem, g_font_badge); SetTextColor(mem, wb.text);
    DrawTextW(mem, wclbl, -1, &b1, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    g_set_hits[g_set_hit_count++] = (HitBox){ b1, SET_HIT_CLEAR_HIS };
    bx += bw1 + sc(12);

    RECT b2 = { bx, y, bx + bw2, y + bh };
    draw_round_box(mem, b2, sc(6), wb.panel, wb.border_control);
    SetTextColor(mem, wb.accent_text);
    DrawTextW(mem, L"Windows Search", -1, &b2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    g_set_hits[g_set_hit_count++] = (HitBox){ b2, SET_HIT_WIN_SET };
    bx += bw2 + sc(12);

    RECT b3 = { bx, y, bx + bw3, y + bh };
    draw_round_box(mem, b3, sc(6), wb.panel, wb.border_control);
    DrawTextW(mem, L"Task Manager", -1, &b3, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    g_set_hits[g_set_hit_count++] = (HitBox){ b3, SET_HIT_TASKMGR };

    RECT theme={bx+bw3+sc(12),y,W-sc(24),y+bh};
    draw_round_box(mem,theme,sc(6),wb.panel,wb.border_control);
    DrawTextW(mem,L"Personalization",-1,&theme,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    g_set_hits[g_set_hit_count++]=(HitBox){theme,SET_HIT_THEME};

    // Index & Hotkey diagnostics card
    y += bh + sc(14);
    RECT diag = { sc(24), y, W - sc(24), H - sc(20) };
    draw_round_box(mem, diag, sc(8), wb.bg, wb.border_subtle);
    char dtxt[512];
    snprintf(dtxt, sizeof(dtxt),
        "Index Service (ZrqFindSvc):  %s   |   Indexed entries: %llu   |   Live USN updates: +%llu   |   Catalog: %d apps/settings/tools\n"
        "Shortcuts:  Ctrl+Alt+Space Toggle   ·   Alt+1..5 Categories   ·   Alt+P Preview   ·   Ctrl+1..4 Sort   ·   Tab Folder Scope   ·   Shift+F10 Menu",
        g_svc_online ? (g_svc_ready ? "Connected (Ready)" : "Connected (Indexing)") : "Offline (apps & settings still available)",
        (unsigned long long)g_svc_entries, (unsigned long long)g_svc_usn, g_catalog_count);
    WCHAR wd[512]; MultiByteToWideChar(CP_UTF8, 0, dtxt, -1, wd, 511);
    RECT drc = { diag.left + sc(14), diag.top + sc(10), diag.right - sc(14), diag.bottom - sc(8) };
    SelectObject(mem, g_font_sub); SetTextColor(mem, wb.muted);
    DrawTextW(mem, wd, -1, &drc, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
}

// ============================================================================
// Main Window Paint (Double-Buffered, Crisp 32-bit ARGB Icons & Thumbnails)
// ============================================================================

static void paint_window(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;

    HDC mem=wb_begin_frame(hwnd,hdc,W,H);
    if(!mem) { EndPaint(hwnd,&ps); return; }

    FillRect(mem, &rc, g_br_bg);
    SetBkMode(mem, TRANSPARENT);

    if (g_settings_open) {
        paint_settings_panel(mem, W, H);
        wb_finish_frame(hwnd,hdc,mem,W,H);
        EndPaint(hwnd, &ps);
        return;
    }

    SetRectEmpty(&preview_open); SetRectEmpty(&preview_actions);
    // 1. Top search bar frame
    RECT inp_box = { sc(16), sc(14), W - sc(16), sc(54) };
    draw_round_box_fill(mem, inp_box, sc(10), wb.panel_top, wb.panel_bottom, wb.border_control);
    RECT underline={sc(21),sc(52),W-sc(21),sc(54)};
    SetDCBrushColor(mem,GetFocus()==g_edit?wb.focus_ring:wb.border_subtle);
    FillRect(mem,&underline,GetStockObject(DC_BRUSH));
    draw_magnifier(mem, sc(32), sc(33), sc(6), wb.accent_text);

    // Right-side header controls: [Sort] [Preview] [Gear]
    g_btn_gear_rc = (RECT){ W - sc(54), sc(19), W - sc(22), sc(49) };
    draw_round_box(mem, g_btn_gear_rc, sc(6), wb.panel, wb.border_control);
    draw_gear_glyph(mem, (g_btn_gear_rc.left + g_btn_gear_rc.right) / 2, (g_btn_gear_rc.top + g_btn_gear_rc.bottom) / 2, wb.text);

    g_btn_prev_rc = (RECT){ W - sc(146), sc(19), W - sc(62), sc(49) };
    draw_round_box(mem, g_btn_prev_rc, sc(6),
        g_settings.show_preview ? wb.selection : wb.panel,
        g_settings.show_preview ? wb.selection_rail : wb.border_control);
    SelectObject(mem, g_font_badge);
    SetTextColor(mem, g_settings.show_preview ? wb.accent_text : wb.muted);
    DrawTextW(mem, L"Preview", -1, &g_btn_prev_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    static const WCHAR* kSortW[4] = { L"Relevance", L"Size", L"Date", L"Name" };
    g_btn_sort_rc = (RECT){ W - sc(232), sc(19), W - sc(154), sc(49) };
    draw_round_box(mem, g_btn_sort_rc, sc(6), wb.panel, wb.border_control);
    SetTextColor(mem, wb.accent_text);
    DrawTextW(mem, kSortW[g_sort_override & 3], -1, &g_btn_sort_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // 2. Category filter pills + Section header (`Recent searches` / `Results`)
    static const WCHAR* kCats[5] = { L"All", L"Apps", L"Files", L"Folders", L"Settings" };
    int cx = sc(16);
    int cy = sc(62);
    int ch = sc(24);
    for (int i = 0; i < 5; ++i) {
        int cw = (i == 0) ? sc(44) : (i == 4 ? sc(72) : sc(60));
        g_cat_rects[i] = (RECT){ cx, cy, cx + cw, cy + ch };
        int act = (g_active_cat == i);
        if (act) wb_gloss_box(mem, &g_cat_rects[i], sc(12), wb.selection_hi, wb.selection, wb.selection_rail);
        else draw_round_box(mem, g_cat_rects[i], sc(12), wb.panel, wb.border_control);
        SelectObject(mem, g_font_badge);
        SetTextColor(mem, act ? wb.accent_text : wb.muted);
        DrawTextW(mem, kCats[i], -1, &g_cat_rects[i], DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        cx += cw + sc(6);
    }

    int list_right = g_settings.show_preview ? (W - sc(370)) : (W - sc(16));
    hidden_button=(RECT){cx+sc(4),cy,cx+sc(148),cy+ch};
    if(include_hidden) wb_gloss_box(mem,&hidden_button,sc(12),wb.selection_hi,wb.selection,wb.selection_rail);
    else draw_round_box(mem,hidden_button,sc(12),wb.panel,wb.border_control);
    SetTextColor(mem,include_hidden?wb.accent_text:wb.text);
    DrawTextW(mem,include_hidden?L"✓ Include hidden":L"Include hidden",-1,&hidden_button,DT_SINGLELINE|DT_CENTER|DT_VCENTER);
    cx=hidden_button.right;
    RECT sec_rc = { cx + sc(10), cy, list_right - sc(74), cy + ch };
    WCHAR wsec[96]; MultiByteToWideChar(CP_UTF8, 0, g_section_hdr, -1, wsec, 95);
    SelectObject(mem, g_font_title);
    SetTextColor(mem, wb.text);
    if(sec_rc.right>sec_rc.left+sc(84)) DrawTextW(mem, wsec, -1, &sec_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SetRectEmpty(&g_btn_clear_rec_rc);
    if (g_showing_recent && g_recent_count > 0) {
        g_btn_clear_rec_rc = (RECT){ list_right - sc(64), cy + sc(2), list_right - sc(4), cy + ch - sc(2) };
        SelectObject(mem, g_font_badge);
        SetTextColor(mem, wb.muted);
        DrawTextW(mem, L"Clear", -1, &g_btn_clear_rec_rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }

    int list_top = calc_list_top();
    if (g_scope[0] != '\0') {
        RECT chip = { sc(16), sc(90), W - sc(16), sc(112) };
        SelectObject(mem, g_font_badge);
        SetTextColor(mem, wb.accent_text);
        char scope_lbl[600];
        snprintf(scope_lbl, sizeof(scope_lbl), "Scope: %s   (Backspace on empty query to clear)", g_scope);
        WCHAR ws[600]; MultiByteToWideChar(CP_UTF8, 0, scope_lbl, -1, ws, 599);
        DrawTextW(mem, ws, -1, &chip, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    HPEN pen_div = CreatePen(PS_SOLID, 1, wb.border);
    HGDIOBJ old_p = SelectObject(mem, pen_div);
    MoveToEx(mem, sc(16), list_top - sc(4), NULL);
    LineTo(mem, W - sc(16), list_top - sc(4));

    if(!g_row_count) {
        RECT empty={sc(32),list_top+sc(56),list_right-sc(24),list_top+sc(112)};
        SelectObject(mem,g_font_hdr); SetTextColor(mem,wb.muted);
        DrawTextW(mem,GetWindowTextLengthW(g_edit)?L"No results on this PC":L"Type to search this PC",-1,&empty,DT_CENTER|DT_SINGLELINE);
    }
    // 3. Result / Recent Rows
    int list_bot = H - sc(32);
    int row_h = sc(48);
    int vis = (list_bot - list_top) / row_h;
    int icon_px = sc(24);

    for (int i = 0; i < vis && (g_scroll + i) < g_row_count; ++i) {
        int idx = g_scroll + i;
        const UiRow* r = &g_rows[idx];
        RECT rrect = { sc(12), list_top + i * row_h, list_right, list_top + (i + 1) * row_h - sc(2) };
        if (idx == g_selected) {
            wb_gloss_box(mem, &rrect, sc(6), wb.selection_hi, wb.selection, wb.selection_rail);
            RECT bar = { rrect.left, rrect.top + sc(6), rrect.left + sc(3), rrect.bottom - sc(6) };
            HBRUSH acc = CreateSolidBrush(wb.accent_hi);
            FillRect(mem, &bar, acc);
            DeleteObject(acc);
        }

        // Crisp 32-bit ARGB Shell Icon (or clean vector icon for Calc/Web)
        int icon_x = rrect.left + sc(12);
        int icon_y = rrect.top + (row_h - sc(2) - icon_px) / 2;
        int text_left = rrect.left + sc(46);

        if (r->kind == REQ_KIND_CALC) {
            RECT cb = { icon_x, icon_y, icon_x + icon_px, icon_y + icon_px };
            draw_round_box(mem, cb, sc(6), wb.panel, wb.ok);
            SelectObject(mem, g_font_title); SetTextColor(mem, wb.ok);
            DrawTextW(mem, L"=", -1, &cb, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (r->kind == REQ_KIND_RUN_CMD) {
            RECT cb = { icon_x, icon_y, icon_x + icon_px, icon_y + icon_px };
            draw_round_box(mem, cb, sc(6), wb.selection, wb.accent);
            SelectObject(mem, g_font_title); SetTextColor(mem, wb.accent_text);
            DrawTextW(mem, L">", -1, &cb, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (r->kind == REQ_KIND_KILL_PROC) {
            RECT cb = { icon_x, icon_y, icon_x + icon_px, icon_y + icon_px };
            draw_round_box(mem, cb, sc(6), wb.border, wb.error);
            SelectObject(mem, g_font_title); SetTextColor(mem, wb.text);
            DrawTextW(mem, L"X", -1, &cb, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (r->kind == REQ_KIND_URL) {
            draw_magnifier(mem, icon_x + icon_px / 2, icon_y + icon_px / 2, sc(6), wb.accent_text);
        } else {
            HBITMAP ico = req_icon_cache_get(r->path, r->kind, icon_px);
            if (ico) {
                req_draw_argb_bitmap(mem, ico, icon_x, icon_y, icon_px, icon_px);
            } else {
                RECT fb = { icon_x, icon_y, icon_x + icon_px, icon_y + icon_px };
                draw_round_box(mem, fb, sc(5), wb.panel, wb.border_control);
                SelectObject(mem, g_font_badge); SetTextColor(mem, wb.accent_text);
                DrawTextW(mem, r->kind == REQ_KIND_SETTING ? L"S" : (r->kind == REQ_KIND_DIR ? L"D" : L"A"),
                    -1, &fb, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
        }

        // Right-aligned metadata / relative timestamp
        RECT sz_rc = { rrect.right - sc(164), rrect.top + sc(5), rrect.right - sc(10), rrect.top + sc(24) };
        if (r->meta_str[0]) {
            WCHAR wsz[64]; MultiByteToWideChar(CP_UTF8, 0, r->meta_str, -1, wsz, 63);
            SelectObject(mem, g_font_badge); SetTextColor(mem, wb.muted);
            DrawTextW(mem, wsz, -1, &sz_rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }

        // Title
        RECT title_rc = { text_left, rrect.top + sc(4), rrect.right - sc(168), rrect.top + sc(24) };
        WCHAR wdisp[256]; MultiByteToWideChar(CP_UTF8, 0, r->display, -1, wdisp, 255);
        SelectObject(mem, g_font_title);
        SetTextColor(mem, r->kind == REQ_KIND_CALC ? wb.ok : wb.text);
        DrawTextW(mem, wdisp, -1, &title_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

        // Subtext or content snippet
        RECT sub_rc = { text_left, rrect.top + sc(24), rrect.right - sc(12), rrect.bottom - sc(2) };
        if (r->snippet[0]) {
            WCHAR wsn[256]; MultiByteToWideChar(CP_UTF8, 0, r->snippet, -1, wsn, 255);
            SelectObject(mem, g_font_mono); SetTextColor(mem, wb.ok);
            DrawTextW(mem, wsn, -1, &sub_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        } else {
            WCHAR wsub[4096]={0}; MultiByteToWideChar(CP_UTF8, 0, r->subtext, -1, wsub, 4096);
            SelectObject(mem, g_font_sub); SetTextColor(mem, wb.muted);
            DrawTextW(mem, wsub, -1, &sub_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }

    // 4. Right-hand Rich Preview Pane (`Alt+P`)
    if (g_settings.show_preview) {
        int px = list_right + sc(10);
        SelectObject(mem, pen_div);
        MoveToEx(mem, px, list_top, NULL);
        LineTo(mem, px, list_bot);

        RECT prc = { px + sc(12), list_top + sc(4), W - sc(16), list_bot - sc(4) };
        if (g_row_count > 0 && g_selected < g_row_count) {
            const UiRow* sel = &g_rows[g_selected];
            int py = prc.top;

            if(sel->kind==REQ_KIND_APP||sel->kind==REQ_KIND_SETTING||sel->kind==REQ_KIND_SYSTEM) {
                int size=sc(48);
                HBITMAP app=req_icon_cache_get(sel->path,sel->kind,size);
                int center=(prc.right+prc.left)/2;
                if(app) req_draw_argb_bitmap(mem,app,center-size/2,py+sc(34),size,size);
                WCHAR title[300]={0}; MultiByteToWideChar(CP_UTF8,0,sel->display,-1,title,300);
                RECT text={prc.left,py+sc(94),prc.right,py+sc(124)};
                SelectObject(mem,g_font_input); SetTextColor(mem,wb.text);
                DrawTextW(mem,title,-1,&text,DT_CENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
                OffsetRect(&text,0,sc(32));
                SelectObject(mem,g_font_sub); SetTextColor(mem,wb.muted);
                DrawTextW(mem,sel->kind==REQ_KIND_APP?L"App":sel->kind==REQ_KIND_SETTING?L"Windows setting":L"System tool",-1,&text,DT_CENTER|DT_SINGLELINE);
                preview_open=(RECT){prc.left+sc(24),py+sc(166),prc.right-sc(24),py+sc(204)};
                preview_actions=preview_open; OffsetRect(&preview_actions,0,sc(48));
                wb_gloss_box(mem,&preview_open,sc(8),wb.accent_hi,wb.accent_lo,wb.accent);
                draw_round_box(mem,preview_actions,sc(8),wb.panel,wb.border_control);
                SelectObject(mem,g_font_hdr); SetTextColor(mem,wb.on_accent);
                DrawTextW(mem,L"Open",-1,&preview_open,DT_CENTER|DT_SINGLELINE|DT_VCENTER);
                SetTextColor(mem,wb.text);
                DrawTextW(mem,L"More options",-1,&preview_actions,DT_CENTER|DT_SINGLELINE|DT_VCENTER);
            } else {
            // Header with 32x32 icon + title
            int hdr_ico = sc(28);
            int hdr_tx = prc.left;
            if (sel->kind != REQ_KIND_CALC && sel->kind != REQ_KIND_URL) {
                HBITMAP big = req_icon_cache_get(sel->path, sel->kind, hdr_ico);
                if (big) {
                    req_draw_argb_bitmap(mem, big, prc.left, py, hdr_ico, hdr_ico);
                    hdr_tx = prc.left + hdr_ico + sc(8);
                }
            }
            RECT phdr = { hdr_tx, py + sc(2), prc.right, py + sc(26) };
            WCHAR wt[256]; MultiByteToWideChar(CP_UTF8, 0, sel->display, -1, wt, 255);
            SelectObject(mem, g_font_title); SetTextColor(mem, wb.text);
            DrawTextW(mem, wt, -1, &phdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            py += sc(32);

            // Structured metadata lines (size, date, EXIF/audio/doc properties)
            if (g_rich_prev.meta_lines[0]) {
                RECT pmeta = { prc.left, py, prc.right, py + sc(62) };
                WCHAR wm[512]; MultiByteToWideChar(CP_UTF8, 0, g_rich_prev.meta_lines, -1, wm, 511);
                SelectObject(mem, g_font_badge); SetTextColor(mem, wb.accent_text);
                int mh = DrawTextW(mem, wm, -1, &pmeta, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
                py += (mh > sc(62) ? sc(62) : mh) + sc(8);
            }

            // Native Shell Thumbnail (for images, PDFs, videos, Office docs)
            if (g_rich_prev.thumb_bmp && g_rich_prev.thumb_w > 0 && g_rich_prev.thumb_h > 0) {
                int box_w = prc.right - prc.left;
                int box_h = sc(175);
                if (py + box_h + sc(40) > prc.bottom) box_h = prc.bottom - py - sc(40);
                if (box_h > sc(48)) {
                    RECT tbox = { prc.left, py, prc.right, py + box_h };
                    draw_round_box(mem, tbox, sc(6), wb.bg, wb.border_subtle);
                    double sx = (double)(box_w - sc(12)) / (double)g_rich_prev.thumb_w;
                    double sy = (double)(box_h - sc(12)) / (double)g_rich_prev.thumb_h;
                    double k = sx < sy ? sx : sy;
                    if (k > 1.0) k = 1.0;
                    int dw = (int)(g_rich_prev.thumb_w * k);
                    int dh = (int)(g_rich_prev.thumb_h * k);
                    if (dw < 1) dw = 1;
                    if (dh < 1) dh = 1;
                    int dx = prc.left + (box_w - dw) / 2;
                    int dy = py + (box_h - dh) / 2;
                    req_draw_argb_bitmap(mem, g_rich_prev.thumb_bmp, dx, dy, dw, dh);
                    py += box_h + sc(8);
                }
            }

            // Text / OOXML / Hints Body Box
            if (py + sc(32) < prc.bottom) {
                RECT pbox = { prc.left, py, prc.right, prc.bottom };
                draw_round_box(mem, pbox, sc(6), wb.bg, wb.panel);
                RECT ptxt = { pbox.left + sc(8), pbox.top + sc(8), pbox.right - sc(8), pbox.bottom - sc(8) };
                const char* body = g_rich_prev.text_body[0] ? g_rich_prev.text_body :
                    (g_rich_prev.thumb_bmp ? "Thumbnail & Shell properties loaded.\nEnter: Open · Ctrl+Enter: Reveal" : "Loading preview...");
                WCHAR wbody[2048];
                MultiByteToWideChar(CP_UTF8, 0, body, -1, wbody, 2047);
                SelectObject(mem, g_font_mono);
                SetTextColor(mem, g_rich_prev.is_binary && !g_rich_prev.text_body[0] ? wb.muted : wb.text);
                DrawTextW(mem, wbody, -1, &ptxt, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
            }
            }
        } else {
            SelectObject(mem, g_font_sub); SetTextColor(mem, wb.muted);
            DrawTextW(mem, L"Select a result to see a preview.",
                -1, &prc, DT_LEFT | DT_WORDBREAK);
        }
    }

    // 5. Footer bar
    SelectObject(mem, pen_div);
    MoveToEx(mem, sc(16), H - sc(30), NULL);
    LineTo(mem, W - sc(16), H - sc(30));
    RECT foot = { sc(18), H - sc(28), W - sc(18), H - sc(4) };
    WCHAR wfoot[360]; MultiByteToWideChar(CP_UTF8, 0, g_status_text, -1, wfoot, 359);
    SelectObject(mem, g_font_sub); SetTextColor(mem, wb.muted);
    if(include_hidden) {
        RECT note=foot;
        note.right=note.left+sc(242);
        SetTextColor(mem,wb.accent_text);
        DrawTextW(mem,L"Hidden items included until close",-1,&note,DT_LEFT|DT_VCENTER|DT_SINGLELINE);
        foot.left=note.right;
        SetTextColor(mem,wb.muted);
    }
    DrawTextW(mem, wfoot, -1, &foot, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    SelectObject(mem, old_p);
    DeleteObject(pen_div);

    wb_finish_frame(hwnd,hdc,mem,W,H);
    EndPaint(hwnd, &ps);
}

// ============================================================================
// Main Window Procedure
// ============================================================================

static void handle_settings_click(POINT pt) {
    for (int i = 0; i < g_set_hit_count; ++i) {
        if (!PtInRect(&g_set_hits[i].rc, pt)) continue;
        switch (g_set_hits[i].id) {
            case SET_HIT_RECENT:
                g_settings.show_recent = !g_settings.show_recent;
                if(!req_settings_save(&g_settings)) {
                    g_settings.show_recent = !g_settings.show_recent;
                    MessageBoxW(g_hwnd,L"Could not save preferences. The change was undone.",L"Search",MB_ICONWARNING);
                }
                break;
            case SET_HIT_PREVIEW:
                g_settings.show_preview = !g_settings.show_preview;
                if(!req_settings_save(&g_settings)) {
                    g_settings.show_preview = !g_settings.show_preview;
                    MessageBoxW(g_hwnd,L"Could not save preferences. The change was undone.",L"Search",MB_ICONWARNING);
                }
                resize_for_preview_state();
                break;
            case SET_HIT_CALC:
                g_settings.show_calculator = !g_settings.show_calculator;
                if(!req_settings_save(&g_settings)) {
                    g_settings.show_calculator = !g_settings.show_calculator;
                    MessageBoxW(g_hwnd,L"Could not save preferences. The change was undone.",L"Search",MB_ICONWARNING);
                }
                break;
            case SET_HIT_SYSTEM:
                g_settings.show_system_tools = !g_settings.show_system_tools;
                if(!req_settings_save(&g_settings)) {
                    g_settings.show_system_tools = !g_settings.show_system_tools;
                    MessageBoxW(g_hwnd,L"Could not save preferences. The change was undone.",L"Search",MB_ICONWARNING);
                }
                break;
            case SET_HIT_CLEAR_HIS:
                req_history_clear(g_recent, &g_recent_count);
                break;
            case SET_HIT_WIN_SET:
                ShellExecuteW(NULL, L"open", L"ms-settings:search", NULL, NULL, SW_SHOWNORMAL);
                break;
            case SET_HIT_THEME:
                wb_personalize(g_hwnd);
                break;
            case SET_HIT_TASKMGR:
                launch_requiem_taskmgr();
                break;
            case SET_HIT_CLOSE:
                toggle_settings_panel();
                return;
            default:
                break;
        }
        InvalidateRect(g_hwnd, NULL, FALSE);
        return;
    }
}

static LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_HOTKEY:
            if (wp == ZRQ_HOTKEY_ID) { if (g_visible) hide_popup(); else show_popup(""); }
            return 0;

        case WM_SETTINGCHANGE: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case 0x0320:
            if(wb_refresh_colors()) {
                wb_replace_brush(&g_br_bg,wb.surface); wb_replace_brush(&g_br_input,wb.panel);
                RedrawWindow(hwnd,NULL,NULL,RDW_INVALIDATE|RDW_ALLCHILDREN);
            }
            break;
        case WM_SIZE: {
            if (g_edit) {
                int W = LOWORD(lp);
                int ew = W - sc(310);
                if (ew < sc(120)) ew = sc(120);
                MoveWindow(g_edit, sc(48), sc(21), ew, sc(26), TRUE);
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        case WM_DPICHANGED: {
            const RECT* nr = (const RECT*)lp;
            int raw_dpi = HIWORD(wp);
            if (raw_dpi < 96) raw_dpi = 96;
            g_dpi = nr ? wb_move_dpi(nr, raw_dpi, g_settings.show_preview ? 960 : 720, 520) : raw_dpi;
            req_icon_cache_clear();
            if (nr) {
                MONITORINFO mi; mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(MonitorFromRect(nr, MONITOR_DEFAULTTONEAREST), &mi)) {
                    int mw = mi.rcWork.right - mi.rcWork.left;
                    int mh = mi.rcWork.bottom - mi.rcWork.top;
                    int w = nr->right - nr->left;
                    int h = nr->bottom - nr->top;
                    if (w > mw - 16) w = mw - 16;
                    if (h > mh - 16) h = mh - 16;
                    int x = nr->left, y = nr->top;
                    if (x < mi.rcWork.left + 8) x = mi.rcWork.left + 8;
                    if (y < mi.rcWork.top + 8) y = mi.rcWork.top + 8;
                    if (x + w > mi.rcWork.right - 8) x = mi.rcWork.right - 8 - w;
                    if (y + h > mi.rcWork.bottom - 8) y = mi.rcWork.bottom - 8 - h;
                    SetWindowPos(hwnd, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
                } else {
                    SetWindowPos(hwnd, NULL, nr->left, nr->top, nr->right - nr->left, nr->bottom - nr->top, SWP_NOZORDER | SWP_NOACTIVATE);
                }
            }
            recreate_fonts_and_layout();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        case WM_TIMER:
            if(wp==7310) {
                if(!catalog_worker || g_in_context_menu || WaitForSingleObject(catalog_worker,0)!=WAIT_OBJECT_0) return 0;
                KillTimer(hwnd,7310);
                DWORD count=0;
                GetExitCodeThread(catalog_worker,&count);
                CloseHandle(catalog_worker); catalog_worker=NULL;
                if(count>0&&count<=REQ_MAX_CATALOG) {
                    free(g_catalog);
                    g_catalog=pending_catalog;
                    g_catalog_count=(int)count;
                    if(g_visible&&!g_settings_open&&!g_in_du_mode&&g_selected==0&&
                       (g_row_count==0 || g_active_cat==REQ_CAT_APPS || !GetWindowTextLengthW(g_edit) ||
                        (g_rows[0].kind!=REQ_KIND_RUN_CMD && g_rows[0].kind!=REQ_KIND_KILL_PROC))) {
                        run_live_query();
                    }
                } else free(pending_catalog);
                pending_catalog=NULL;
                return 0;
            }
            if (wp == ZRQ_TIMER_PREVIEW) {
                KillTimer(hwnd, ZRQ_TIMER_PREVIEW);
                refresh_preview_now();
                return 0;
            }
            break;

        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                if (g_settings_open) toggle_settings_panel();
                else hide_popup();
                return 0;
            }
            break;

        case WM_COPYDATA: {
            const COPYDATASTRUCT* cds = (const COPYDATASTRUCT*)lp;
            if (cds && cds->dwData == ZRQ_COPYDATA_SHOW) {
                char sc_buf[512] = "";
                if (cds->lpData && cds->cbData > 0) {
                    size_t n = cds->cbData < sizeof(sc_buf) - 1 ? cds->cbData : sizeof(sc_buf) - 1;
                    memcpy(sc_buf, cds->lpData, n); sc_buf[n] = '\0';
                }
                SetWindowTextW(g_edit, L"");
                show_popup(sc_buf);
                return TRUE;
            }
            break;
        }

        case WM_COMMAND:
            if (LOWORD(wp) == ZRQ_EDIT_ID && HIWORD(wp) == EN_CHANGE) { run_live_query(); return 0; }
            break;

        case WM_CTLCOLOREDIT: {
            HDC ehdc = (HDC)wp;
            SetTextColor(ehdc, wb.text);
            SetBkColor(ehdc, wb.panel);
            return (LRESULT)g_br_input;
        }

        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE && g_visible && !g_preview_mode && !g_in_context_menu) hide_popup();
            return 0;

        case WM_MOUSEWHEEL: {
            static int carry;
            int steps=wb_wheel_steps(&carry,wp);
            if(!g_settings_open&&steps) move_selection(-steps);
        }
            return 0;

        case WM_RBUTTONUP: {
            if (g_settings_open) return 0;
            int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
            RECT rc; GetClientRect(hwnd, &rc);
            int list_right = g_settings.show_preview ? ((rc.right - rc.left) - sc(370)) : ((rc.right - rc.left) - sc(16));
            int list_top = calc_list_top();
            int row_h = sc(48);
            if (y >= list_top && y < rc.bottom - sc(32) && x <= list_right) {
                int idx = g_scroll + (y - list_top) / row_h;
                if (idx >= 0 && idx < g_row_count) {
                    POINT spt = { x, y };
                    ClientToScreen(hwnd, &spt);
                    show_row_context_menu(idx, spt.x, spt.y);
                }
            }
            return 0;
        }

        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if (g_settings_open) {
                if (msg == WM_LBUTTONDOWN) handle_settings_click(pt);
                return 0;
            }
            if (msg == WM_LBUTTONDOWN) {
                if(g_settings.show_preview&&g_selected>=0&&g_selected<g_row_count) {
                    if(PtInRect(&preview_open,pt)) { open_row_action(g_selected,0,0); return 0; }
                    if(PtInRect(&preview_actions,pt)) { SendMessageW(g_edit,WM_KEYDOWN,VK_APPS,0); return 0; }
                }
                if(PtInRect(&hidden_button,pt)) {
                    include_hidden=!include_hidden;
                    run_live_query();
                    SetFocus(g_edit);
                    return 0;
                }
                if (PtInRect(&g_btn_gear_rc, pt)) { toggle_settings_panel(); return 0; }
                if (PtInRect(&g_btn_prev_rc, pt)) {
                    g_settings.show_preview = !g_settings.show_preview;
                    if(!req_settings_save(&g_settings)) {
                    g_settings.show_preview = !g_settings.show_preview;
                    MessageBoxW(g_hwnd,L"Could not save preferences. The change was undone.",L"Search",MB_ICONWARNING);
                }
                    resize_for_preview_state();
                    if (g_settings.show_preview) refresh_preview_now();
                    return 0;
                }
                if (PtInRect(&g_btn_sort_rc, pt)) {
                    g_sort_override = (uint8_t)((g_sort_override + 1) & 3);
                    run_live_query();
                    return 0;
                }
                if (!IsRectEmpty(&g_btn_clear_rec_rc) && PtInRect(&g_btn_clear_rec_rc, pt)) {
                    req_history_clear(g_recent, &g_recent_count);
                    run_live_query();
                    return 0;
                }
                for (int i = 0; i < 5; ++i) {
                    if (PtInRect(&g_cat_rects[i], pt)) {
                        g_active_cat = i;
                        run_live_query();
                        return 0;
                    }
                }
            }

            RECT rc; GetClientRect(hwnd, &rc);
            int list_right = g_settings.show_preview ? ((rc.right - rc.left) - sc(370)) : ((rc.right - rc.left) - sc(16));
            int list_top = calc_list_top();
            int row_h = sc(48);
            if (pt.y >= list_top && pt.y < rc.bottom - sc(32) && pt.x <= list_right) {
                int idx = g_scroll + (pt.y - list_top) / row_h;
                if (idx >= 0 && idx < g_row_count) {
                    g_selected = idx;
                    schedule_preview();
                    InvalidateRect(hwnd, NULL, FALSE);
                    if (msg == WM_LBUTTONDBLCLK) open_row_action(idx, 0, 0);
                }
            }
            if (!g_settings_open && g_edit) SetFocus(g_edit);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            paint_window(hwnd);
            return 0;
        case WM_DESTROY: wb_drop_frame(hwnd);
            UnregisterHotKey(hwnd, ZRQ_HOTKEY_ID);
            req_rich_preview_free(&g_rich_prev);
            req_icon_cache_clear();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int32_t zrq_ui_run(const char* initial_scope, size_t scope_len, uint8_t show_now) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    char scope_z[512] = "";
    if (initial_scope && scope_len > 0) {
        size_t n = scope_len < sizeof(scope_z) - 1 ? scope_len : sizeof(scope_z) - 1;
        memcpy(scope_z, initial_scope, n); scope_z[n] = '\0';
    }

    g_preview_mode = (wcsstr(GetCommandLineW(), L"--preview") != NULL) ? 1 : 0;
    if (g_preview_mode) show_now = 1;

    WCHAR mutex_name[320]=ZRQ_UI_MUTEX;
    if(g_preview_mode) {
        WCHAR desktop[256]; DWORD bytes;
        if(!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,desktop,sizeof(desktop),&bytes)) {
            CoUninitialize(); return -1;
        }
        swprintf(mutex_name,ARRAYSIZE(mutex_name),L"Local\\ZrqUiPreviewMutex_%ls",desktop);
    }
    HANDLE hmut=CreateMutexW(NULL,FALSE,mutex_name);
    if(hmut&&GetLastError()==ERROR_ALREADY_EXISTS) {
        if(show_now||scope_z[0]) {
            HWND existing=NULL;
            while((existing=FindWindowExW(NULL,existing,ZRQ_UI_CLASS,NULL))) {
                if(!GetPropW(existing,mutex_name)) continue;
                DWORD pid=0;
                GetWindowThreadProcessId(existing,&pid);
                if(pid) AllowSetForegroundWindow(pid);
                COPYDATASTRUCT cds={ZRQ_COPYDATA_SHOW,(DWORD)(strlen(scope_z)+1),scope_z};
                SendMessageTimeoutW(existing,WM_COPYDATA,0,(LPARAM)&cds,SMTO_ABORTIFHUNG|SMTO_BLOCK,1500,NULL);
                break;
            }
        }
        CloseHandle(hmut);
        CoUninitialize();
        return 0;
    }

    req_settings_load(&g_settings);
    g_recent_count = req_history_load(g_recent, REQ_MAX_RECENT);
    g_catalog=calloc(REQ_MAX_CATALOG,sizeof(*g_catalog));
    if(!g_catalog) return -3;
    g_catalog_count=req_catalog_builtin(g_catalog,REQ_MAX_CATALOG);

    HINSTANCE hinst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc; memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = main_wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = ZRQ_UI_CLASS;
    wb_class_icons(&wc);
    if (!RegisterClassExW(&wc)) return -1;

    g_hwnd = CreateWindowExW(
        g_preview_mode ? WS_EX_TOPMOST : (WS_EX_TOPMOST | WS_EX_TOOLWINDOW),
        ZRQ_UI_CLASS, L"Search",
        WS_POPUP | WS_BORDER, 0, 0, 1120, 600,
        NULL, NULL, hinst, NULL
    );
    if (!g_hwnd) return -2;
    SetPropW(g_hwnd,mutex_name,(HANDLE)1);

    g_dpi = (int)GetDpiForWindow(g_hwnd);
    if (g_dpi < 96) g_dpi = 96;

    BOOL dark = wb.dark;
    DWORD corner = DWMWCP_ROUND;
    COLORREF bcol = wb.border;
    DwmSetWindowAttribute(g_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DwmSetWindowAttribute(g_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    DwmSetWindowAttribute(g_hwnd, DWMWA_BORDER_COLOR, &bcol, sizeof(bcol));

    g_br_bg = CreateSolidBrush(wb.surface);
    g_br_input = CreateSolidBrush(wb.panel);
    g_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        sc(48), sc(21), sc(810), sc(26), g_hwnd, (HMENU)(intptr_t)ZRQ_EDIT_ID, hinst, NULL);
    recreate_fonts_and_layout();
    SendMessageW(g_edit,0x1501,TRUE,(LPARAM)L"Search apps, settings and files on this PC");
    g_orig_edit_proc = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)edit_subclass_proc);

    if (!g_preview_mode) {
        RegisterHotKey(g_hwnd, ZRQ_HOTKEY_ID, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_SPACE);
    }
    refresh_apps(g_hwnd);
    if (show_now || scope_z[0] != '\0') show_popup(scope_z);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if(catalog_worker) {
        // A shell extension may be slow. Its private buffer belongs to that thread until process exit.
        if(WaitForSingleObject(catalog_worker,0)==WAIT_OBJECT_0) free(pending_catalog);
        CloseHandle(catalog_worker);
    }
    free(g_catalog);
    if (g_font_input) DeleteObject(g_font_input);
    if (g_font_title) DeleteObject(g_font_title);
    if (g_font_sub)   DeleteObject(g_font_sub);
    if (g_font_badge) DeleteObject(g_font_badge);
    if (g_font_mono)  DeleteObject(g_font_mono);
    if (g_font_hdr)   DeleteObject(g_font_hdr);
    DeleteObject(g_br_bg);
    DeleteObject(g_br_input);
    if (hmut) CloseHandle(hmut);
    CoUninitialize();
    return 0;
}
