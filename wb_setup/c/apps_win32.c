#include "../../wb_native/c/path.h"
#include "../../wb_native/c/theme.h"
// WinBlood Settings — Narrow Win32 Installed Apps Inventory, Event-Driven Registry Watcher,
// Async Icon/Size Worker & Responsive Settings UI (`wb_setup_apps_*`).
//
// Strict invariants:
//   - NEVER calls MSI repair APIs (no MsiGetProductInfo / MsiConfigureProduct / Win32_Product).
//   - Read-only registry + AppModel enumeration only; zero credential access.
//   - Event-driven RegNotifyChangeKeyValue watcher uses 0% idle CPU.
//   - Explicit user confirmation (defaulting to Cancel/No) before any official uninstaller launch.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

typedef LONG (WINAPI *PFN_OpenPackageInfoByFullName)(PCWSTR, const UINT32, void**);
typedef LONG (WINAPI *PFN_ClosePackageInfo)(void*);
typedef LONG (WINAPI *PFN_GetPackageApplicationIds)(void*, UINT32*, BYTE*, UINT32*);

static PFN_OpenPackageInfoByFullName pfn_OpenPkgInfo = NULL;
static PFN_ClosePackageInfo pfn_ClosePkgInfo = NULL;
static PFN_GetPackageApplicationIds pfn_GetPkgAppIds = NULL;
static int g_appmodel_init = 0;

static void init_appmodel_procs(void) {
    if (g_appmodel_init) return;
    g_appmodel_init = 1;
    HMODULE hm = GetModuleHandleW(L"kernelbase.dll");
    if (!hm) hm = GetModuleHandleW(L"kernel32.dll");
    if (!hm) return;
    pfn_OpenPkgInfo = (PFN_OpenPackageInfoByFullName)GetProcAddress(hm, "OpenPackageInfoByFullName");
    pfn_ClosePkgInfo = (PFN_ClosePackageInfo)GetProcAddress(hm, "ClosePackageInfo");
    pfn_GetPkgAppIds = (PFN_GetPackageApplicationIds)GetProcAddress(hm, "GetPackageApplicationIds");
}

static int msix_has_applications(const WCHAR* pkg_full_name) {
    init_appmodel_procs();
    if (!pfn_OpenPkgInfo || !pfn_ClosePkgInfo || !pfn_GetPkgAppIds) return 1;
    void* info = NULL;
    if (pfn_OpenPkgInfo(pkg_full_name, 0, &info) != ERROR_SUCCESS || !info) return 0;
    UINT32 buf_len = 0, count = 0;
    LONG rc = pfn_GetPkgAppIds(info, &buf_len, NULL, &count);
    pfn_ClosePkgInfo(info);
    if (rc == ERROR_INSUFFICIENT_BUFFER || rc == ERROR_SUCCESS) return (count > 0 || buf_len > 0) ? 1 : 0;
    return 0;
}

static void clean_tsv_str(char* s) {
    for (; *s; ++s) {
        if (*s == '\t' || *s == '\r' || *s == '\n') *s = ' ';
    }
}

static int wide_to_u8(const WCHAR* w, char* out, size_t cap) {
    if (!w || !w[0] || cap < 2) { if (cap > 0) out[0] = '\0'; return 0; }
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap - 1, NULL, NULL);
    if (n <= 0) { out[0] = '\0'; return 0; }
    out[cap - 1] = '\0';
    clean_tsv_str(out);
    return n - 1;
}

static int reg_str(HKEY hk, const WCHAR* name, WCHAR* out, DWORD chars) {
    DWORD type = 0, cb = chars * sizeof(WCHAR);
    out[0] = L'\0';
    if (RegQueryValueExW(hk, name, NULL, &type, (LPBYTE)out, &cb) != ERROR_SUCCESS) return 0;
    if (type != REG_SZ && type != REG_EXPAND_SZ) { out[0] = L'\0'; return 0; }
    out[chars - 1] = L'\0';
    if (type == REG_EXPAND_SZ && wcschr(out, L'%')) {
        WCHAR exp[1024];
        DWORD en = ExpandEnvironmentStringsW(out, exp, 1023);
        if (en > 0 && en < 1024) wcsncpy(out, exp, chars - 1);
    }
    return out[0] != L'\0';
}

static int reg_dword(HKEY hk, const WCHAR* name, DWORD* out) {
    DWORD type = 0, cb = sizeof(DWORD), val = 0;
    if (RegQueryValueExW(hk, name, NULL, &type, (LPBYTE)&val, &cb) != ERROR_SUCCESS) return 0;
    if (type != REG_DWORD) return 0;
    *out = val;
    return 1;
}

static int contains_ci(const char* hay, const char* needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t nl = strlen(needle);
    for (const char* p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nl) return 1;
    }
    return 0;
}

static void query_key_stamp(HKEY root, const WCHAR* subkey, REGSAM sam, uint64_t* out_ft, DWORD* out_cnt) {
    *out_ft = 0; *out_cnt = 0;
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | sam, &hk) != ERROR_SUCCESS) return;
    DWORD subkeys = 0;
    FILETIME ft = {0, 0};
    if (RegQueryInfoKeyW(hk, NULL, NULL, NULL, &subkeys, NULL, NULL, NULL, NULL, NULL, NULL, &ft) == ERROR_SUCCESS) {
        *out_ft = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
        *out_cnt = subkeys;
    }
    RegCloseKey(hk);
}

static const WCHAR* kUninstallSubkey = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
static const WCHAR* kMsixSubkey      = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages";

int32_t wb_setup_apps_fingerprint(uint8_t* out_buf, size_t out_cap) {
    if (!out_buf || out_cap < 64) return 0;
    uint64_t t1 = 0, t2 = 0, t3 = 0, t4 = 0;
    DWORD c1 = 0, c2 = 0, c3 = 0, c4 = 0;
    query_key_stamp(HKEY_LOCAL_MACHINE, kUninstallSubkey, KEY_WOW64_64KEY, &t1, &c1);
    query_key_stamp(HKEY_LOCAL_MACHINE, kUninstallSubkey, KEY_WOW64_32KEY, &t2, &c2);
    query_key_stamp(HKEY_CURRENT_USER,  kUninstallSubkey, 0,               &t3, &c3);
    query_key_stamp(HKEY_CURRENT_USER,  kMsixSubkey,      0,               &t4, &c4);
    int n = snprintf((char*)out_buf, out_cap, "h64:%llx:%lu|h32:%llx:%lu|hcu:%llx:%lu|msix:%llx:%lu",
        (unsigned long long)t1, (unsigned long)c1,
        (unsigned long long)t2, (unsigned long)c2,
        (unsigned long long)t3, (unsigned long)c3,
        (unsigned long long)t4, (unsigned long)c4);
    return (n > 0 && (size_t)n < out_cap) ? n : 0;
}

static void scan_uninstall_hive(
    HKEY root,
    REGSAM sam,
    const char* reg_src,
    const char* scope,
    char* dst,
    size_t cap,
    size_t* pos
) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, kUninstallSubkey, 0, KEY_READ | sam, &hk) != ERROR_SUCCESS) return;

    WCHAR sub[256];
    for (DWORD idx = 0; ; ++idx) {
        DWORD slen = ARRAYSIZE(sub);
        LONG rc = RegEnumKeyExW(hk, idx, sub, &slen, NULL, NULL, NULL, NULL);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;

        HKEY item = NULL;
        if (RegOpenKeyExW(hk, sub, 0, KEY_READ | sam, &item) != ERROR_SUCCESS) continue;

        WCHAR wdisp[256], wpub[256], wver[128], wloc[512], wdate[64], wicon[512], wun[512], wmod[512], wpar[128], wrel[64];
        DWORD sys_comp = 0, win_inst = 0, est_kb = 0;

        int has_name = reg_str(item, L"DisplayName", wdisp, ARRAYSIZE(wdisp));
        int has_sys  = reg_dword(item, L"SystemComponent", &sys_comp);
        int has_par  = reg_str(item, L"ParentKeyName", wpar, ARRAYSIZE(wpar));
        int has_rel  = reg_str(item, L"ReleaseType", wrel, ARRAYSIZE(wrel));
        int has_un   = reg_str(item, L"UninstallString", wun, ARRAYSIZE(wun));
        if (!has_un) has_un = reg_str(item, L"QuietUninstallString", wun, ARRAYSIZE(wun));

        if (!has_name || (has_sys && sys_comp == 1) || has_par || !has_un ||
            (has_rel && (_wcsicmp(wrel, L"Security Update") == 0 || _wcsicmp(wrel, L"Update") == 0 || _wcsicmp(wrel, L"Hotfix") == 0))) {
            RegCloseKey(item);
            continue;
        }

        reg_str(item, L"Publisher", wpub, ARRAYSIZE(wpub));
        reg_str(item, L"DisplayVersion", wver, ARRAYSIZE(wver));
        reg_str(item, L"InstallLocation", wloc, ARRAYSIZE(wloc));
        reg_str(item, L"InstallDate", wdate, ARRAYSIZE(wdate));
        reg_str(item, L"DisplayIcon", wicon, ARRAYSIZE(wicon));
        reg_str(item, L"ModifyPath", wmod, ARRAYSIZE(wmod));
        reg_dword(item, L"WindowsInstaller", &win_inst);
        reg_dword(item, L"EstimatedSize", &est_kb);
        RegCloseKey(item);

        char usub[260], udisp[320], upub[260], uver[128], uloc[520], udate[64], uicon[520], uun[520], umod[520];
        wide_to_u8(sub, usub, sizeof(usub));
        wide_to_u8(wdisp, udisp, sizeof(udisp));
        wide_to_u8(wpub, upub, sizeof(upub));
        wide_to_u8(wver, uver, sizeof(uver));
        wide_to_u8(wloc, uloc, sizeof(uloc));
        wide_to_u8(wdate, udate, sizeof(udate));
        wide_to_u8(wicon, uicon, sizeof(uicon));
        wide_to_u8(wun, uun, sizeof(uun));
        wide_to_u8(wmod, umod, sizeof(umod));

        const char* kind = (win_inst == 1 || contains_ci(uun, "msiexec")) ? "msi" : "win32";
        char id[320];
        snprintf(id, sizeof(id), "%s:%s:%s", kind, reg_src, usub);

        if (*pos + 1600 >= cap) break;
        int n = snprintf(dst + *pos, cap - *pos,
            "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%lu\t%s\t%s\t%s\t\t\n",
            id, udisp, upub, uver, kind, reg_src, scope, uloc, udate, (unsigned long)est_kb, uicon, uun, umod);
        if (n > 0 && *pos + (size_t)n < cap) *pos += (size_t)n;
    }
    RegCloseKey(hk);
}

static void read_manifest_hints(const WCHAR* pkg_root, char* pub_out, size_t pub_cap, char* logo_out, size_t logo_cap) {
    WCHAR mf[1024];
    _snwprintf(mf, 1023, L"%ls\\AppxManifest.xml", pkg_root);
    mf[1023] = L'\0';
    HANDLE hf = CreateFileW(mf, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return;
    char buf[16384];
    DWORD got = 0;
    if (ReadFile(hf, buf, sizeof(buf) - 1, &got, NULL) && got > 0) {
        buf[got] = '\0';
        const char* p0 = strstr(buf, "<PublisherDisplayName>");
        if (p0) {
            p0 += 22;
            const char* p1 = strstr(p0, "</PublisherDisplayName>");
            if (p1 && p1 > p0 && (size_t)(p1 - p0) < pub_cap - 1) {
                size_t l = (size_t)(p1 - p0);
                memcpy(pub_out, p0, l); pub_out[l] = '\0';
                clean_tsv_str(pub_out);
            }
        }
        const char* l0 = strstr(buf, "<Logo>");
        if (l0) {
            l0 += 6;
            const char* l1 = strstr(l0, "</Logo>");
            if (l1 && l1 > l0 && (size_t)(l1 - l0) < logo_cap - 1) {
                size_t l = (size_t)(l1 - l0);
                memcpy(logo_out, l0, l); logo_out[l] = '\0';
                clean_tsv_str(logo_out);
            }
        }
    }
    CloseHandle(hf);
}

static void parse_msix_identity(const char* pkg_full, char* name_out, size_t nc, char* ver_out, size_t vc, char* fam_out, size_t fc) {
    name_out[0] = ver_out[0] = fam_out[0] = '\0';
    const char* u1 = strchr(pkg_full, '_');
    if (!u1) { snprintf(name_out, nc, "%s", pkg_full); return; }
    size_t nl = (size_t)(u1 - pkg_full);
    if (nl >= nc) nl = nc - 1;
    memcpy(name_out, pkg_full, nl); name_out[nl] = '\0';

    const char* u2 = strchr(u1 + 1, '_');
    if (u2) {
        size_t vl = (size_t)(u2 - (u1 + 1));
        if (vl >= vc) vl = vc - 1;
        memcpy(ver_out, u1 + 1, vl); ver_out[vl] = '\0';
    }
    const char* last_u = strrchr(pkg_full, '_');
    if (last_u && last_u > u1) {
        snprintf(fam_out, fc, "%s_%s", name_out, last_u + 1);
    }
}

static void scan_msix_registry(char* dst, size_t cap, size_t* pos) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kMsixSubkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return;

    WCHAR pkg[260];
    for (DWORD idx = 0; ; ++idx) {
        DWORD plen = ARRAYSIZE(pkg);
        LONG rc = RegEnumKeyExW(hk, idx, pkg, &plen, NULL, NULL, NULL, NULL);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;

        HKEY item = NULL;
        if (RegOpenKeyExW(hk, pkg, 0, KEY_READ, &item) != ERROR_SUCCESS) continue;

        WCHAR wdisp[384], wroot[512];
        int has_disp = reg_str(item, L"DisplayName", wdisp, ARRAYSIZE(wdisp));
        int has_root = reg_str(item, L"PackageRootFolder", wroot, ARRAYSIZE(wroot));
        RegCloseKey(item);

        if (!has_disp || !has_root) continue;
        if (wcsstr(wroot, L"\\Windows\\SystemApps\\") || wcsstr(wroot, L"\\WINDOWS\\SystemApps\\") ||
            wcsstr(wroot, L"\\Windows\\ImmersiveControlPanel")) continue;
        if (!msix_has_applications(pkg)) continue;

        char upkg[260], pname[180], pver[64], pfam[220];
        wide_to_u8(pkg, upkg, sizeof(upkg));
        parse_msix_identity(upkg, pname, sizeof(pname), pver, sizeof(pver), pfam, sizeof(pfam));

        WCHAR resolved[384];
        resolved[0] = L'\0';
        if (wdisp[0] == L'@') {
            if (FAILED(SHLoadIndirectString(wdisp, resolved, ARRAYSIZE(resolved), NULL))) resolved[0] = L'\0';
        } else if (_wcsnicmp(wdisp, L"ms-resource:", 12) == 0) {
            WCHAR ind[512];
            const WCHAR* res = wdisp + 12;
            while (*res == L'/') res++;
            WCHAR wpn[180]; MultiByteToWideChar(CP_UTF8, 0, pname, -1, wpn, 179);
            if (wcschr(res, L'/')) _snwprintf(ind, 511, L"@{%ls?ms-resource://%ls/%ls}", pkg, wpn, res);
            else _snwprintf(ind, 511, L"@{%ls?ms-resource://%ls/Resources/%ls}", pkg, wpn, res);
            ind[511] = L'\0';
            if (FAILED(SHLoadIndirectString(ind, resolved, ARRAYSIZE(resolved), NULL))) {
                _snwprintf(ind, 511, L"@{%ls?ms-resource://%ls/resources/%ls}", pkg, wpn, res);
                ind[511] = L'\0';
                if (FAILED(SHLoadIndirectString(ind, resolved, ARRAYSIZE(resolved), NULL))) resolved[0] = L'\0';
            }
        } else {
            wcsncpy(resolved, wdisp, ARRAYSIZE(resolved) - 1);
        }

        char udisp[320], uroot[520], upub[160] = "", ulogo[260] = "", uicon[640] = "";
        wide_to_u8(resolved, udisp, sizeof(udisp));
        if (!udisp[0] || strncmp(udisp, "ms-resource:", 12) == 0 || udisp[0] == '@') {
            snprintf(udisp, sizeof(udisp), "%s", pname);
        }
        wide_to_u8(wroot, uroot, sizeof(uroot));
        read_manifest_hints(wroot, upub, sizeof(upub), ulogo, sizeof(ulogo));
        if (ulogo[0]) snprintf(uicon, sizeof(uicon), "%s\\%s", uroot, ulogo);
        if (!upub[0]) {
            const char* dot = strchr(pname, '.');
            if (dot && (size_t)(dot - pname) < sizeof(upub) - 1) {
                memcpy(upub, pname, (size_t)(dot - pname));
                upub[dot - pname] = '\0';
            }
        }

        char id[300];
        snprintf(id, sizeof(id), "msix:%s", upkg);
        if (*pos + 1600 >= cap) break;
        int n = snprintf(dst + *pos, cap - *pos,
            "%s\t%s\t%s\t%s\tmsix\tmsix\tuser\t%s\t\t0\t%s\t\t\t%s\t%s\n",
            id, udisp, upub, pver, uroot, uicon, upkg, pfam);
        if (n > 0 && *pos + (size_t)n < cap) *pos += (size_t)n;
    }
    RegCloseKey(hk);
}

int32_t wb_setup_apps_scan_source_tsv(uint8_t source_mask, uint8_t* out_buf, size_t out_cap) {
    if (!out_buf || out_cap < 256) return 0;
    char* dst = (char*)out_buf;
    size_t pos = 0;
    if (source_mask & 1) scan_uninstall_hive(HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, "hklm64", "machine", dst, out_cap, &pos);
    if (source_mask & 2) scan_uninstall_hive(HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, "hklm32", "machine", dst, out_cap, &pos);
    if (source_mask & 4) scan_uninstall_hive(HKEY_CURRENT_USER,  0,               "hkcu",   "user",    dst, out_cap, &pos);
    if (source_mask & 8) scan_msix_registry(dst, out_cap, &pos);
    dst[pos] = '\0';
    return (int32_t)pos;
}

#define WM_APP_APPS_CHANGED    (WM_APP + 71)
#define WM_APP_APPS_META_READY (WM_APP + 72)

typedef struct {
    HWND notify_hwnd;
    HANDLE stop_event;
    HANDLE thread;
    volatile LONG last_mask;
} AppsRegWatcher;

static DWORD WINAPI apps_watcher_thread(void* arg) {
    AppsRegWatcher* w = (AppsRegWatcher*)arg;
    HKEY keys[4] = { NULL, NULL, NULL, NULL };
    HANDLE ev[5] = { NULL, NULL, NULL, NULL, w->stop_event };
    const HKEY roots[4] = { HKEY_LOCAL_MACHINE, HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER, HKEY_CURRENT_USER };
    const WCHAR* paths[4] = { kUninstallSubkey, kUninstallSubkey, kUninstallSubkey, kMsixSubkey };
    const REGSAM sams[4] = { KEY_NOTIFY | KEY_WOW64_64KEY, KEY_NOTIFY | KEY_WOW64_32KEY, KEY_NOTIFY, KEY_NOTIFY };

    for (int i = 0; i < 4; ++i) {
        ev[i] = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (RegOpenKeyExW(roots[i], paths[i], 0, sams[i], &keys[i]) == ERROR_SUCCESS && ev[i]) {
            RegNotifyChangeKeyValue(keys[i], TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET, ev[i], TRUE);
        }
    }

    for (;;) {
        DWORD wr = WaitForMultipleObjects(5, ev, FALSE, INFINITE);
        if (wr == WAIT_OBJECT_0 + 4 || wr == WAIT_FAILED) break;
        if (wr >= WAIT_OBJECT_0 && wr < WAIT_OBJECT_0 + 4) {
            int idx = (int)(wr - WAIT_OBJECT_0);
            LONG mask = (1L << idx);
            if (keys[idx]) {
                RegNotifyChangeKeyValue(keys[idx], TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET, ev[idx], TRUE);
            }
            if (WaitForSingleObject(w->stop_event, 200) == WAIT_OBJECT_0) break;
            for (int j = 0; j < 4; ++j) {
                if (ev[j] && WaitForSingleObject(ev[j], 0) == WAIT_OBJECT_0) {
                    mask |= (1L << j);
                    if (keys[j]) RegNotifyChangeKeyValue(keys[j], TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET, ev[j], TRUE);
                }
            }
            InterlockedOr(&w->last_mask, mask);
            if (w->notify_hwnd) PostMessageW(w->notify_hwnd, WM_APP_APPS_CHANGED, (WPARAM)mask, 0);
        }
    }

    for (int i = 0; i < 4; ++i) {
        if (keys[i]) RegCloseKey(keys[i]);
        if (ev[i]) CloseHandle(ev[i]);
    }
    return 0;
}

#define MAX_UI_APPS 1024

typedef struct {
    char id[280], name[260], publisher[180], version[64];
    char source_kind[16], reg_source[16], scope[16];
    char install_loc[520], install_date[32], icon_src[520];
    char uninstall_cmd[520], modify_cmd[520], pkg_full[260], pkg_family[220];
    uint64_t size_kb;
    int size_measured;
    HICON hicon;
    int icon_attempted;
} UiAppRow;

static UiAppRow* g_apps = NULL;
static int g_apps_cnt = 0;
static int g_vis_idx[MAX_UI_APPS];
static int g_vis_cnt = 0;
static int g_apps_scroll = 0, g_apps_sel = 0;
static int g_apps_filter = 0;
static int g_apps_sort = 0;
static char g_apps_query[128] = "";
static char g_apps_status[240] = "Cached inventory ready · Event-driven watcher active";

static HWND g_apps_hwnd = NULL;
static HFONT g_af_h = NULL, g_af_b = NULL, g_af_n = NULL, g_af_s = NULL;
static int g_apps_action = 0;
static AppsRegWatcher g_watcher = {0};
static HANDLE g_meta_thread = NULL;
static volatile LONG g_meta_stop = 0;
static CRITICAL_SECTION g_apps_cs;
static int g_apps_cs_init = 0;

static RECT rc_tab_pers, rc_tab_disk, rc_btn_refresh;
static RECT rc_filter[4], rc_sort[3], rc_search;
static RECT rc_btn_storage, rc_btn_folder, rc_btn_uninstall, rc_btn_modify;

static void fmt_kb(uint64_t kb, char* out, size_t cap) {
    if (kb == 0) snprintf(out, cap, "—");
    else if (kb >= 1048576ULL) snprintf(out, cap, "%.2f GB", (double)kb / 1048576.0);
    else if (kb >= 1024ULL) snprintf(out, cap, "%.1f MB", (double)kb / 1024.0);
    else snprintf(out, cap, "%llu KB", (unsigned long long)kb);
}

static int cmp_vis_app(const void* a, const void* b) {
    const UiAppRow* x = &g_apps[*(const int*)a];
    const UiAppRow* y = &g_apps[*(const int*)b];
    if (g_apps_sort == 1) {
        if (x->size_kb > y->size_kb) return -1;
        if (x->size_kb < y->size_kb) return 1;
    } else if (g_apps_sort == 2) {
        int d = strcmp(y->install_date, x->install_date);
        if (d != 0) return d;
    }
    return _stricmp(x->name, y->name);
}

static void rebuild_visible_apps(void) {
    g_vis_cnt = 0;
    for (int i = 0; i < g_apps_cnt; ++i) {
        UiAppRow* a = &g_apps[i];
        if (g_apps_filter == 1 && strcmp(a->source_kind, "win32") != 0) continue;
        if (g_apps_filter == 2 && strcmp(a->source_kind, "msi") != 0) continue;
        if (g_apps_filter == 3 && strcmp(a->source_kind, "msix") != 0) continue;
        if (g_apps_query[0]) {
            if (!contains_ci(a->name, g_apps_query) &&
                !contains_ci(a->publisher, g_apps_query) &&
                !contains_ci(a->source_kind, g_apps_query)) continue;
        }
        g_vis_idx[g_vis_cnt++] = i;
    }
    if (g_vis_cnt > 1) qsort(g_vis_idx, (size_t)g_vis_cnt, sizeof(int), cmp_vis_app);
    if (g_apps_sel >= g_vis_cnt) g_apps_sel = g_vis_cnt > 0 ? g_vis_cnt - 1 : 0;
    if (g_apps_scroll > g_vis_cnt - 1) g_apps_scroll = 0;
}

static void async_sum_dir(const WCHAR* dir, uint64_t* bytes, int* budget, int depth) {
    if (depth > 8 || *budget <= 0 || InterlockedCompareExchange(&g_meta_stop, 0, 0)) return;
    WCHAR pat[1080];
    size_t L = wcslen(dir);
    if (L > 0 && dir[L - 1] == L'\\') _snwprintf(pat, 1079, L"%ls*", dir);
    else _snwprintf(pat, 1079, L"%ls\\*", dir);
    pat[1079] = L'\0';
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (*budget <= 0 || InterlockedCompareExchange(&g_meta_stop, 0, 0)) break;
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (_wcsicmp(fd.cFileName, L"OneDrive") == 0) continue;
        (*budget)--;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            WCHAR sub[1080];
            if (L + wcslen(fd.cFileName) + 2 >= 1079) continue;
            if (L > 0 && dir[L - 1] == L'\\') _snwprintf(sub, 1079, L"%ls%ls", dir, fd.cFileName);
            else _snwprintf(sub, 1079, L"%ls\\%ls", dir, fd.cFileName);
            sub[1079] = L'\0';
            if (wb_extend(sub, 1080)) async_sum_dir(sub, bytes, budget, depth + 1);
        } else {
            *bytes += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

static HICON extract_app_icon_async(const UiAppRow* a) {
    char src[520];
    snprintf(src, sizeof(src), "%s", a->icon_src);
    if (!src[0]) return NULL;
    char* p = src;
    if (*p == '"') { p++; char* q = strchr(p, '"'); if (q) *q = '\0'; }
    int icon_idx = 0;
    char* comma = strrchr(p, ',');
    if (comma) { *comma = '\0'; icon_idx = atoi(comma + 1); }
    WCHAR wp[520];
    if (MultiByteToWideChar(CP_UTF8, 0, p, -1, wp, 519) <= 0) return NULL;
    HICON hsm = NULL;
    if (ExtractIconExW(wp, icon_idx, NULL, &hsm, 1) > 0 && hsm) return hsm;
    SHFILEINFOW sfi;
    memset(&sfi, 0, sizeof(sfi));
    if (SHGetFileInfoW(wp, 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_SMALLICON) && sfi.hIcon) return sfi.hIcon;
    return NULL;
}

static DWORD WINAPI apps_meta_worker(void* arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (int i = 0; i < g_apps_cnt; ++i) {
        if (InterlockedCompareExchange(&g_meta_stop, 0, 0)) break;
        UiAppRow snap;
        EnterCriticalSection(&g_apps_cs);
        if (i >= g_apps_cnt) { LeaveCriticalSection(&g_apps_cs); break; }
        snap = g_apps[i];
        LeaveCriticalSection(&g_apps_cs);

        int changed = 0;
        HICON ico = NULL;
        if (!snap.icon_attempted && snap.icon_src[0]) {
            ico = extract_app_icon_async(&snap);
            changed = 1;
        }
        uint64_t measured_kb = 0;
        if (snap.size_kb == 0 && snap.size_measured == 0 && snap.install_loc[0] &&
            !contains_ci(snap.install_loc, "\\OneDrive") &&
            _stricmp(snap.install_loc, "C:\\Windows") != 0 &&
            _stricmp(snap.install_loc, "C:\\Program Files") != 0 &&
            _stricmp(snap.install_loc, "C:\\Program Files (x86)") != 0) {
            WCHAR wloc[1024];
            if (utf8_to_wide_ext(snap.install_loc, wloc, 1024) > 0) {
                DWORD attr = GetFileAttributesW(wloc);
                if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
                    uint64_t bytes = 0; int budget = 4096;
                    async_sum_dir(wloc, &bytes, &budget, 0);
                    if (bytes > 0) { measured_kb = (bytes + 1023ULL) / 1024ULL; changed = 1; }
                }
            }
        }
        if (changed && !InterlockedCompareExchange(&g_meta_stop, 0, 0)) {
            EnterCriticalSection(&g_apps_cs);
            if (i < g_apps_cnt && strcmp(g_apps[i].id, snap.id) == 0) {
                g_apps[i].icon_attempted = 1;
                if (ico) { if (g_apps[i].hicon) DestroyIcon(g_apps[i].hicon); g_apps[i].hicon = ico; ico = NULL; }
                if (measured_kb > 0) { g_apps[i].size_kb = measured_kb; g_apps[i].size_measured = 2; }
            }
            LeaveCriticalSection(&g_apps_cs);
            if (ico) DestroyIcon(ico);
            if (g_apps_hwnd) PostMessageW(g_apps_hwnd, WM_APP_APPS_META_READY, (WPARAM)i, 0);
        } else if (ico) {
            DestroyIcon(ico);
        }
    }
    return 0;
}

static void stop_meta_worker(void) {
    InterlockedExchange(&g_meta_stop, 1);
    if (g_meta_thread) {
        WaitForSingleObject(g_meta_thread, 3000);
        CloseHandle(g_meta_thread);
        g_meta_thread = NULL;
    }
}

static void start_meta_worker(void) {
    stop_meta_worker();
    InterlockedExchange(&g_meta_stop, 0);
    g_meta_thread = CreateThread(NULL, 0, apps_meta_worker, NULL, 0, NULL);
}

int32_t wb_setup_apps_set_ui_tsv(const uint8_t* tsv_u8, size_t tlen, const uint8_t* status_u8, size_t slen) {
    if (!g_apps_cs_init) { InitializeCriticalSection(&g_apps_cs); g_apps_cs_init = 1; }
    stop_meta_worker();
    if (!g_apps) g_apps = (UiAppRow*)calloc(MAX_UI_APPS, sizeof(UiAppRow));
    if (!g_apps) return 0;

    EnterCriticalSection(&g_apps_cs);
    for (int i = 0; i < g_apps_cnt; ++i) {
        if (g_apps[i].hicon) { DestroyIcon(g_apps[i].hicon); g_apps[i].hicon = NULL; }
    }
    g_apps_cnt = 0;

    if (tsv_u8 && tlen > 0) {
        char* copy = (char*)malloc(tlen + 1);
        if (copy) {
            memcpy(copy, tsv_u8, tlen); copy[tlen] = '\0';
            char* p = copy;
            while (*p && g_apps_cnt < MAX_UI_APPS) {
                char* nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                if (*p) {
                    char* cols[15] = {0};
                    int ci = 0; char* c = p;
                    while (ci < 15) {
                        cols[ci++] = c;
                        char* t = strchr(c, '\t');
                        if (!t) break;
                        *t = '\0';
                        c = t + 1;
                    }
                    if (ci >= 13) {
                        UiAppRow* r = &g_apps[g_apps_cnt++];
                        memset(r, 0, sizeof(*r));
                        snprintf(r->id, sizeof(r->id), "%s", cols[0]);
                        snprintf(r->name, sizeof(r->name), "%s", cols[1]);
                        snprintf(r->publisher, sizeof(r->publisher), "%s", cols[2]);
                        snprintf(r->version, sizeof(r->version), "%s", cols[3]);
                        snprintf(r->source_kind, sizeof(r->source_kind), "%s", cols[4]);
                        snprintf(r->reg_source, sizeof(r->reg_source), "%s", cols[5]);
                        snprintf(r->scope, sizeof(r->scope), "%s", cols[6]);
                        snprintf(r->install_loc, sizeof(r->install_loc), "%s", cols[7]);
                        snprintf(r->install_date, sizeof(r->install_date), "%s", cols[8]);
                        r->size_kb = _strtoui64(cols[9], NULL, 10);
                        r->size_measured = r->size_kb > 0 ? 1 : 0;
                        snprintf(r->icon_src, sizeof(r->icon_src), "%s", cols[10]);
                        snprintf(r->uninstall_cmd, sizeof(r->uninstall_cmd), "%s", cols[11]);
                        snprintf(r->modify_cmd, sizeof(r->modify_cmd), "%s", cols[12]);
                        if (ci >= 14) snprintf(r->pkg_full, sizeof(r->pkg_full), "%s", cols[13]);
                        if (ci >= 15) snprintf(r->pkg_family, sizeof(r->pkg_family), "%s", cols[14]);
                    }
                }
                if (!nl) break;
                p = nl + 1;
            }
            free(copy);
        }
    }
    if (status_u8 && slen > 0) {
        size_t sn = slen < sizeof(g_apps_status) - 1 ? slen : sizeof(g_apps_status) - 1;
        memcpy(g_apps_status, status_u8, sn); g_apps_status[sn] = '\0';
    }
    rebuild_visible_apps();
    LeaveCriticalSection(&g_apps_cs);

    if (g_apps_hwnd) {
        InvalidateRect(g_apps_hwnd, NULL, FALSE);
        start_meta_worker();
    }
    return g_apps_cnt;
}

static void launch_disk_for_app(HWND owner, const UiAppRow* a) {
    WCHAR exe[MAX_PATH] = {0};
    if (GetModuleFileNameW(NULL, exe, MAX_PATH) >= MAX_PATH) return;
    WCHAR* sl = wcsrchr(exe, L'\\');
    if (!sl || wcscpy_s(sl + 1, MAX_PATH - (sl + 1 - exe), L"wb-disk.exe")) return;
    char args_u8[1200];
    if (a) snprintf(args_u8, sizeof(args_u8), "--app-storage \"%s\" \"%s\" \"%s\"", a->name, a->install_loc, a->publisher);
    else snprintf(args_u8, sizeof(args_u8), "--cleanup");
    WCHAR wargs[1200] = {0};
    MultiByteToWideChar(CP_UTF8, 0, args_u8, -1, wargs, 1199);
    if ((INT_PTR)ShellExecuteW(owner, L"open", exe, wargs, NULL, SW_SHOWNORMAL) <= 32) {
        MessageBoxW(owner, L"Keep wb-disk.exe beside wb-setup.exe to inspect app storage.", L"Disk Analyzer", MB_OK | MB_ICONWARNING);
    }
}

static void confirm_and_uninstall_ui(HWND owner, const UiAppRow* a, int is_modify) {
    if (!a) return;
    const char* raw_cmd = is_modify ? a->modify_cmd : a->uninstall_cmd;
    int is_msix = (strcmp(a->source_kind, "msix") == 0);
    if (!is_msix && (!raw_cmd || !raw_cmd[0])) {
        MessageBoxW(owner, L"No official uninstaller path is registered for this application.", L"Installed Apps", MB_OK | MB_ICONINFORMATION);
        return;
    }
    WCHAR msg[1024];
    WCHAR wn[260] = {0}, wp[180] = {0}, wcmd[520] = {0};
    MultiByteToWideChar(CP_UTF8, 0, a->name, -1, wn, 259);
    MultiByteToWideChar(CP_UTF8, 0, a->publisher, -1, wp, 179);
    MultiByteToWideChar(CP_UTF8, 0, is_msix ? a->pkg_full : raw_cmd, -1, wcmd, 519);
    swprintf(msg, 1024,
        L"%ls \"%ls\"?\n\nPublisher: %ls\nType: %hs\nOfficial path:\n%ls\n\n"
        L"WinBlood only invokes the official uninstaller after your explicit confirmation and never calls MSI repair APIs.",
        is_modify ? L"Open official modifier for" : L"Launch official uninstaller for",
        wn, wp[0] ? wp : L"(Unknown)", a->source_kind, wcmd);
    int ans = MessageBoxW(owner, msg, is_modify ? L"Confirm Modify App" : L"Confirm Uninstall App",
                          MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
    if (ans != IDYES) return;

    if (is_msix) {
        ShellExecuteW(owner, L"open", L"ms-settings:appsfeatures", NULL, NULL, SW_SHOWNORMAL);
        return;
    }
    if (strpbrk(raw_cmd, "|&;><`\r\n") != NULL) {
        MessageBoxW(owner, L"Blocked unsafe characters in the registered UninstallString.", L"Safety Check", MB_OK | MB_ICONERROR);
        return;
    }
    char safe_cmd[640];
    snprintf(safe_cmd, sizeof(safe_cmd), "%s", raw_cmd);
    if (!is_modify && contains_ci(safe_cmd, "msiexec")) {
        char* p = strstr(safe_cmd, "/I");
        if (!p) p = strstr(safe_cmd, "/i");
        if (p) p[1] = 'X';
    }
    WCHAR wlaunch[640] = {0};
    MultiByteToWideChar(CP_UTF8, 0, safe_cmd, -1, wlaunch, 639);
    STARTUPINFOW si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (CreateProcessW(NULL, wlaunch, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        MessageBoxW(owner, L"Could not launch the official uninstaller. Try running it with administrator permission if required.", L"Uninstall", MB_OK | MB_ICONWARNING);
    }
}

static void draw_apps_u8(HDC m, HFONT f, COLORREF col, RECT r, const char* s, UINT fl) {
    WCHAR w[640] = {0};
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 639);
    SelectObject(m, f); SetTextColor(m, col);
    DrawTextW(m, w, -1, &r, fl | DT_NOPREFIX);
}

static void draw_apps_btn(HDC m, RECT r, const char* label, int active, COLORREF col) {
    SetDCBrushColor(m, active ? wb.selection : wb.panel);
    FillRect(m, &r, GetStockObject(DC_BRUSH));
    SetDCBrushColor(m, active ? wb.accent : wb.border_control);
    FrameRect(m, &r, GetStockObject(DC_BRUSH));
    draw_apps_u8(m, g_af_s, active ? wb.accent_text : col, r, label, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
}

static void paint_apps_window(HWND hwnd) {
    PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    HDC mem = wb_begin_frame(hwnd, hdc, W, H);
    if (!mem) { EndPaint(hwnd, &ps); return; }
    SetDCBrushColor(mem, wb.bg); FillRect(mem, &rc, GetStockObject(DC_BRUSH));
    SetBkMode(mem, TRANSPARENT);

    draw_apps_u8(mem, g_af_h, wb.text, (RECT){ 20, 12, W - 380, 44 }, "Installed Apps", DT_SINGLELINE | DT_VCENTER);
    rc_tab_pers    = (RECT){ W - 360, 16, W - 244, 46 };
    rc_tab_disk    = (RECT){ W - 236, 16, W - 114, 46 };
    rc_btn_refresh = (RECT){ W - 106, 16, W - 20,  46 };
    draw_apps_btn(mem, rc_tab_pers, "Personalization", 0, wb.text);
    draw_apps_btn(mem, rc_tab_disk, "Disk Analyzer", 0, wb.text);
    draw_apps_btn(mem, rc_btn_refresh, "Refresh", 0, wb.accent_text);

    draw_apps_u8(mem, g_af_s, wb.muted, (RECT){ 20, 46, W - 20, 68 }, g_apps_status, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    int fy = 74;
    rc_search = (RECT){ 20, fy, 300, fy + 30 };
    SetDCBrushColor(mem, wb.surface); FillRect(mem, &rc_search, GetStockObject(DC_BRUSH));
    SetDCBrushColor(mem, wb.border_control); FrameRect(mem, &rc_search, GetStockObject(DC_BRUSH));
    char sq[160];
    if (g_apps_query[0]) snprintf(sq, sizeof(sq), "Filter: %s_", g_apps_query);
    else snprintf(sq, sizeof(sq), "Type to filter apps, publishers, MSI/MSIX…");
    draw_apps_u8(mem, g_af_s, g_apps_query[0] ? wb.text : wb.muted, (RECT){ 30, fy, 294, fy + 30 }, sq, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    const char* flbl[4] = { "All", "Win32", "MSI", "MSIX" };
    int fx = 312;
    for (int i = 0; i < 4; ++i) {
        rc_filter[i] = (RECT){ fx, fy, fx + 62, fy + 30 };
        draw_apps_btn(mem, rc_filter[i], flbl[i], g_apps_filter == i, wb.text);
        fx += 68;
    }
    const char* slbl[3] = { "Sort: Name", "Sort: Size", "Sort: Date" };
    int sx = W - 20 - 3 * 88;
    for (int i = 0; i < 3; ++i) {
        rc_sort[i] = (RECT){ sx + i * 88, fy, sx + i * 88 + 82, fy + 30 };
        draw_apps_btn(mem, rc_sort[i], slbl[i], g_apps_sort == i, wb.text);
    }

    int list_top = fy + 40;
    int detail_w = W >= 860 ? 320 : 0;
    int list_right = detail_w ? (W - detail_w - 28) : (W - 20);
    int row_h = 48;
    int max_rows = (H - list_top - 36) / row_h;
    if (max_rows < 1) max_rows = 1;

    EnterCriticalSection(&g_apps_cs);
    if (g_apps_scroll > g_vis_cnt - max_rows) g_apps_scroll = g_vis_cnt - max_rows;
    if (g_apps_scroll < 0) g_apps_scroll = 0;

    for (int r = 0; r < max_rows && r + g_apps_scroll < g_vis_cnt; ++r) {
        int idx = g_vis_idx[r + g_apps_scroll];
        UiAppRow* a = &g_apps[idx];
        int y = list_top + r * row_h;
        RECT rr = { 20, y, list_right, y + row_h - 3 };
        int is_sel = (r + g_apps_scroll == g_apps_sel);
        SetDCBrushColor(mem, is_sel ? wb.selection : wb.surface);
        FillRect(mem, &rr, GetStockObject(DC_BRUSH));
        SetDCBrushColor(mem, is_sel ? wb.selection_rail : wb.border);
        FrameRect(mem, &rr, GetStockObject(DC_BRUSH));

        if (a->hicon) {
            DrawIconEx(mem, 28, y + 12, a->hicon, 20, 20, 0, NULL, DI_NORMAL);
        } else {
            RECT ib = { 28, y + 12, 48, y + 32 };
            SetDCBrushColor(mem, wb.panel); FillRect(mem, &ib, GetStockObject(DC_BRUSH));
            draw_apps_u8(mem, g_af_s, wb.muted, ib, a->source_kind[0] == 'm' ? "M" : "W", DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        }

        draw_apps_u8(mem, g_af_b, wb.text, (RECT){ 56, y + 4, list_right - 160, y + 24 }, a->name, DT_SINGLELINE | DT_END_ELLIPSIS);
        char sub[280];
        snprintf(sub, sizeof(sub), "%s%s%s", a->publisher[0] ? a->publisher : "Unknown publisher",
                 a->version[0] ? "  ·  v" : "", a->version);
        draw_apps_u8(mem, g_af_s, wb.muted, (RECT){ 56, y + 24, list_right - 160, y + 42 }, sub, DT_SINGLELINE | DT_END_ELLIPSIS);

        RECT badge = { list_right - 152, y + 11, list_right - 98, y + 33 };
        SetDCBrushColor(mem, wb.panel); FillRect(mem, &badge, GetStockObject(DC_BRUSH));
        draw_apps_u8(mem, g_af_s, wb.accent_text, badge, a->source_kind, DT_SINGLELINE | DT_CENTER | DT_VCENTER);

        char sz[32]; fmt_kb(a->size_kb, sz, sizeof(sz));
        draw_apps_u8(mem, g_af_n, wb.text, (RECT){ list_right - 94, y + 11, list_right - 10, y + 33 }, sz, DT_SINGLELINE | DT_RIGHT | DT_VCENTER);
    }

    SetRectEmpty(&rc_btn_storage); SetRectEmpty(&rc_btn_folder); SetRectEmpty(&rc_btn_uninstall); SetRectEmpty(&rc_btn_modify);
    if (detail_w && g_vis_cnt > 0 && g_apps_sel >= 0 && g_apps_sel < g_vis_cnt) {
        UiAppRow* sel = &g_apps[g_vis_idx[g_apps_sel]];
        RECT dp = { list_right + 12, list_top, W - 20, H - 36 };
        SetDCBrushColor(mem, wb.surface); FillRect(mem, &dp, GetStockObject(DC_BRUSH));
        SetDCBrushColor(mem, wb.border); FrameRect(mem, &dp, GetStockObject(DC_BRUSH));

        int dx = dp.left + 14, dr = dp.right - 14, dy = dp.top + 14;
        draw_apps_u8(mem, g_af_b, wb.text, (RECT){ dx, dy, dr, dy + 28 }, sel->name, DT_SINGLELINE | DT_END_ELLIPSIS); dy += 30;
        char meta[320];
        snprintf(meta, sizeof(meta), "Publisher: %s\nVersion: %s\nType: %s (%s)\nInstalled: %s",
            sel->publisher[0] ? sel->publisher : "—",
            sel->version[0] ? sel->version : "—",
            sel->source_kind, sel->scope,
            sel->install_date[0] ? sel->install_date : "—");
        draw_apps_u8(mem, g_af_s, wb.muted, (RECT){ dx, dy, dr, dy + 82 }, meta, DT_WORDBREAK); dy += 88;

        char sz[48]; fmt_kb(sel->size_kb, sz, sizeof(sz));
        char szl[96];
        snprintf(szl, sizeof(szl), "Size: %s (%s)", sz,
            sel->size_measured == 2 ? "measured async" : (sel->size_measured == 1 ? "registry" : "calculating…"));
        draw_apps_u8(mem, g_af_n, wb.text, (RECT){ dx, dy, dr, dy + 24 }, szl, DT_SINGLELINE | DT_END_ELLIPSIS); dy += 30;

        draw_apps_u8(mem, g_af_s, wb.muted, (RECT){ dx, dy, dr, dy + 18 }, "Install Location:", DT_SINGLELINE); dy += 18;
        draw_apps_u8(mem, g_af_s, wb.text, (RECT){ dx, dy, dr, dy + 36 }, sel->install_loc[0] ? sel->install_loc : "(Managed / Registry-only)", DT_WORDBREAK | DT_END_ELLIPSIS); dy += 44;

        draw_apps_u8(mem, g_af_s, wb.muted, (RECT){ dx, dy, dr, dy + 18 }, "Official Uninstaller:", DT_SINGLELINE); dy += 18;
        const char* uprev = (strcmp(sel->source_kind, "msix") == 0) ? sel->pkg_full : sel->uninstall_cmd;
        draw_apps_u8(mem, g_af_s, wb.muted, (RECT){ dx, dy, dr, dy + 42 }, uprev[0] ? uprev : "(None)", DT_WORDBREAK | DT_END_ELLIPSIS); dy += 50;

        rc_btn_storage = (RECT){ dx, dy, dr, dy + 34 };
        draw_apps_btn(mem, rc_btn_storage, "Inspect Storage in Disk Analyzer", 1, wb.accent_text); dy += 42;

        if (sel->install_loc[0]) {
            rc_btn_folder = (RECT){ dx, dy, dr, dy + 32 };
            draw_apps_btn(mem, rc_btn_folder, "Open Install Folder", 0, wb.text); dy += 40;
        }
        if (sel->modify_cmd[0]) {
            rc_btn_modify = (RECT){ dx, dy, dr, dy + 32 };
            draw_apps_btn(mem, rc_btn_modify, "Modify… (Official)", 0, wb.text); dy += 40;
        }
        rc_btn_uninstall = (RECT){ dx, dy, dr, dy + 34 };
        draw_apps_btn(mem, rc_btn_uninstall, "Uninstall… (Confirm First)", 0, wb.error);
    }
    LeaveCriticalSection(&g_apps_cs);

    char ftr[160];
    snprintf(ftr, sizeof(ftr), "Showing %d of %d installed apps  ·  Read-only registry/AppModel (zero MSI repair)  ·  F5 refreshes", g_vis_cnt, g_apps_cnt);
    draw_apps_u8(mem, g_af_s, wb.muted, (RECT){ 20, H - 28, W - 20, H - 6 }, ftr, DT_SINGLELINE | DT_END_ELLIPSIS);

    wb_finish_frame(hwnd, hdc, mem, W, H);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK apps_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_GETMINMAXINFO: ((MINMAXINFO*)lp)->ptMinTrackSize = (POINT){ 720, 480 }; return 0;
        case WM_SIZE: InvalidateRect(hwnd, NULL, FALSE); return 0;
        case WM_MOUSEWHEEL: {
            static int carry;
            int steps = wb_wheel_steps(&carry, wp);
            if (!steps) return 0;
            g_apps_scroll -= steps;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        case WM_CHAR: {
            if (wp == 8) {
                size_t l = strlen(g_apps_query);
                if (l > 0) g_apps_query[l - 1] = '\0';
            } else if (wp >= 32 && wp < 127) {
                size_t l = strlen(g_apps_query);
                if (l + 1 < sizeof(g_apps_query)) { g_apps_query[l] = (char)wp; g_apps_query[l + 1] = '\0'; }
            } else return 0;
            EnterCriticalSection(&g_apps_cs);
            g_apps_scroll = 0; g_apps_sel = 0;
            rebuild_visible_apps();
            LeaveCriticalSection(&g_apps_cs);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == VK_F5) { g_apps_action = 2; return 0; }
            if (wp == VK_ESCAPE && g_apps_query[0]) {
                g_apps_query[0] = '\0';
                EnterCriticalSection(&g_apps_cs); rebuild_visible_apps(); LeaveCriticalSection(&g_apps_cs);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (wp == VK_UP && g_apps_sel > 0) { g_apps_sel--; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (wp == VK_DOWN && g_apps_sel + 1 < g_vis_cnt) { g_apps_sel++; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if (PtInRect(&rc_tab_pers, pt)) { g_apps_action = 3; return 0; }
            if (PtInRect(&rc_tab_disk, pt)) { launch_disk_for_app(hwnd, NULL); return 0; }
            if (PtInRect(&rc_btn_refresh, pt)) { g_apps_action = 2; return 0; }
            for (int i = 0; i < 4; ++i) {
                if (PtInRect(&rc_filter[i], pt)) {
                    g_apps_filter = i; g_apps_scroll = 0; g_apps_sel = 0;
                    EnterCriticalSection(&g_apps_cs); rebuild_visible_apps(); LeaveCriticalSection(&g_apps_cs);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }
            for (int i = 0; i < 3; ++i) {
                if (PtInRect(&rc_sort[i], pt)) {
                    g_apps_sort = i;
                    EnterCriticalSection(&g_apps_cs); rebuild_visible_apps(); LeaveCriticalSection(&g_apps_cs);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }
            UiAppRow sel_copy; int has_sel = 0;
            EnterCriticalSection(&g_apps_cs);
            if (g_apps_sel >= 0 && g_apps_sel < g_vis_cnt) { sel_copy = g_apps[g_vis_idx[g_apps_sel]]; has_sel = 1; }
            LeaveCriticalSection(&g_apps_cs);
            if (has_sel && PtInRect(&rc_btn_storage, pt)) { launch_disk_for_app(hwnd, &sel_copy); return 0; }
            if (has_sel && !IsRectEmpty(&rc_btn_folder) && PtInRect(&rc_btn_folder, pt)) {
                WCHAR wl[520] = {0}; MultiByteToWideChar(CP_UTF8, 0, sel_copy.install_loc, -1, wl, 519);
                ShellExecuteW(hwnd, L"open", wl, NULL, NULL, SW_SHOWNORMAL);
                return 0;
            }
            if (has_sel && !IsRectEmpty(&rc_btn_modify) && PtInRect(&rc_btn_modify, pt)) { confirm_and_uninstall_ui(hwnd, &sel_copy, 1); return 0; }
            if (has_sel && !IsRectEmpty(&rc_btn_uninstall) && PtInRect(&rc_btn_uninstall, pt)) { confirm_and_uninstall_ui(hwnd, &sel_copy, 0); return 0; }

            int list_top = 114;
            if (pt.y >= list_top && pt.x >= 20) {
                int r = (pt.y - list_top) / 48;
                int idx = g_apps_scroll + r;
                if (idx >= 0 && idx < g_vis_cnt) { g_apps_sel = idx; InvalidateRect(hwnd, NULL, FALSE); }
            }
            return 0;
        }
        case WM_APP_APPS_CHANGED: {
            int mask = (int)(wp & 0xF);
            if (mask > 0) g_apps_action = 10 + mask;
            return 0;
        }
        case WM_APP_APPS_META_READY:
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SETTINGCHANGE: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case 0x0320:
            if (wb_refresh_colors()) RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
            break;
        case WM_PAINT: paint_apps_window(hwnd); return 0;
        case WM_DESTROY:
            stop_meta_worker();
            if (g_watcher.stop_event) SetEvent(g_watcher.stop_event);
            if (g_watcher.thread) { WaitForSingleObject(g_watcher.thread, 2000); CloseHandle(g_watcher.thread); g_watcher.thread = NULL; }
            if (g_watcher.stop_event) { CloseHandle(g_watcher.stop_event); g_watcher.stop_event = NULL; }
            wb_drop_frame(hwnd);
            g_apps_hwnd = NULL;
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int apps_message_loop(void) {
    g_apps_action = 0;
    MSG msg;
    while (!g_apps_action && GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return g_apps_action;
}

int32_t wb_setup_apps_ui_run(void) {
    if (!g_apps_cs_init) { InitializeCriticalSection(&g_apps_cs); g_apps_cs_init = 1; }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED);

    if (!g_apps_hwnd) {
        HINSTANCE hi = GetModuleHandleW(NULL);
        WNDCLASSEXW wc; memset(&wc, 0, sizeof(wc));
        wc.cbSize = sizeof(wc); wc.lpfnWndProc = apps_wnd_proc; wc.hInstance = hi;
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)); wc.lpszClassName = L"WinBloodInstalledAppsClass";
        wb_class_icons(&wc);
        RegisterClassExW(&wc);

        g_af_h = CreateFontW(-22, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_af_b = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_af_n = CreateFontW(-14, 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_af_s = CreateFontW(-13, 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

        g_apps_hwnd = CreateWindowExW(0, L"WinBloodInstalledAppsClass", L"WinBlood Settings — Installed Apps",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 1120, 680, NULL, NULL, hi, NULL);
        if (!g_apps_hwnd) return -1;
        BOOL dark = wb.dark;
        DwmSetWindowAttribute(g_apps_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

        g_watcher.notify_hwnd = g_apps_hwnd;
        g_watcher.stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
        g_watcher.thread = CreateThread(NULL, 0, apps_watcher_thread, &g_watcher, 0, NULL);
        start_meta_worker();
    }
    int act = apps_message_loop();
    if (act == 3 && g_apps_hwnd) DestroyWindow(g_apps_hwnd);
    return act;
}

int32_t wb_setup_apps_ui_continue(void) {
    int act = apps_message_loop();
    if (act == 3 && g_apps_hwnd) DestroyWindow(g_apps_hwnd);
    return act;
}

int32_t wb_setup_apps_watch_idle_probe(uint64_t duration_ms, uint64_t* out_cpu_us, size_t clen, uint64_t* out_events, size_t elen) {
    if (!out_cpu_us || clen < 1 || !out_events || elen < 1) return -1;
    AppsRegWatcher w;
    memset(&w, 0, sizeof(w));
    w.stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!w.stop_event) return -2;
    w.thread = CreateThread(NULL, 0, apps_watcher_thread, &w, 0, NULL);
    if (!w.thread) { CloseHandle(w.stop_event); return -3; }

    FILETIME ct0, et0, kt0, ut0, ct1, et1, kt1, ut1;
    GetProcessTimes(GetCurrentProcess(), &ct0, &et0, &kt0, &ut0);
    Sleep((DWORD)(duration_ms > 10000 ? 10000 : duration_ms));
    GetProcessTimes(GetCurrentProcess(), &ct1, &et1, &kt1, &ut1);

    SetEvent(w.stop_event);
    WaitForSingleObject(w.thread, 2000);
    CloseHandle(w.thread);
    CloseHandle(w.stop_event);

    uint64_t k0 = ((uint64_t)kt0.dwHighDateTime << 32) | kt0.dwLowDateTime;
    uint64_t u0 = ((uint64_t)ut0.dwHighDateTime << 32) | ut0.dwLowDateTime;
    uint64_t k1 = ((uint64_t)kt1.dwHighDateTime << 32) | kt1.dwLowDateTime;
    uint64_t u1 = ((uint64_t)ut1.dwHighDateTime << 32) | ut1.dwLowDateTime;
    out_cpu_us[0] = ((k1 - k0) + (u1 - u0)) / 10ULL;
    out_events[0] = (uint64_t)InterlockedCompareExchange(&w.last_mask, 0, 0);
    return 0;
}
