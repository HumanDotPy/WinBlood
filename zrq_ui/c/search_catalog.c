#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _CRT_SECURE_NO_WARNINGS
#define COBJMACROS

#include "search_catalog.h"
#include <shlobj.h>
#include <shobjidl.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <time.h>

// ============================================================================
// String & Path Helpers
// ============================================================================

static void to_lo(const char* s, char* out, size_t cap) {
    size_t i = 0;
    for (; s && s[i] && i + 1 < cap; ++i) {
        unsigned char c = (unsigned char)s[i];
        out[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c;
    }
    out[i] = '\0';
}

static void get_zrq_data_dir(char* out, size_t cap) {
    char loc[384] = ".";
    GetEnvironmentVariableA("LOCALAPPDATA", loc, sizeof(loc));
    snprintf(out, cap, "%s\\ZeroRequiem", loc);
    CreateDirectoryA(out, NULL);
}

static uint64_t now_unix_sec(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (t > 116444736000000000ULL) ? ((t - 116444736000000000ULL) / 10000000ULL) : 0;
}

static void jesc(const char* in, char* out, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; in && in[i] && j + 2 < cap; ++i) {
        unsigned char c = (unsigned char)in[i];
        if (c == '"' || c == '\\') { out[j++] = '\\'; out[j++] = (char)c; }
        else if (c >= 0x20) out[j++] = (char)c;
    }
    out[j] = '\0';
}

static int jget_str(const char* line, const char* key, char* out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char* p = strstr(line, pat);
    if (!p) return 0;
    p += strlen(pat);
    size_t j = 0;
    while (*p && *p != '"' && j + 1 < cap) {
        if (*p == '\\' && p[1]) { p++; }
        out[j++] = *p++;
    }
    out[j] = '\0';
    return 1;
}

static uint64_t jget_u64(const char* line, const char* key, uint64_t defv) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char* p = strstr(line, pat);
    if (!p) return defv;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') p++;
    if (*p == 't') return 1;
    if (*p == 'f') return 0;
    return _strtoui64(p, NULL, 10);
}

// ============================================================================
// 1. Settings Persistence (%LOCALAPPDATA%\ZeroRequiem\search-settings.json)
// ============================================================================

void req_settings_defaults(ReqSearchSettings* s) {
    s->show_recent = 1;
    s->show_preview = 1;
    s->show_calculator = 1;
    s->show_system_tools = 1;
}

void req_settings_load(ReqSearchSettings* s) {
    req_settings_defaults(s);
    char dir[420], path[480];
    get_zrq_data_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s\\search-settings.json", dir);
    FILE* fp = fopen(path, "rb");
    if (!fp) return;
    char buf[1024];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    s->show_recent       = (int)jget_u64(buf, "show_recent", 1);
    s->show_preview      = (int)jget_u64(buf, "show_preview", 1);
    s->show_calculator   = (int)jget_u64(buf, "show_calculator", 1);
    s->show_system_tools = (int)jget_u64(buf, "show_system_tools", 1);
}

int req_settings_save(const ReqSearchSettings* s) {
    char dir[420], path[480];
    get_zrq_data_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s\\search-settings.json", dir);
    char tmp[520];
    snprintf(tmp,sizeof(tmp),"%s.%lu.tmp",path,GetCurrentProcessId());
    FILE* fp=fopen(tmp,"wbx");
    if(!fp) return 0;
    int n=fprintf(fp,
        "{\"show_recent\":%d,\"show_preview\":%d,\"show_calculator\":%d,\"show_system_tools\":%d}\n",
        s->show_recent ? 1 : 0, s->show_preview ? 1 : 0,
        s->show_calculator ? 1 : 0, s->show_system_tools ? 1 : 0);
    int ok=n>0 && fflush(fp)==0;
    if(fclose(fp)==0 && ok && MoveFileExA(tmp,path,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return 1;
    DeleteFileA(tmp);return 0;
}

// ============================================================================
// 2. Recent Launches & Searches Persistence (search-history.jsonl)
// ============================================================================

static void save_history_file(const ReqRecentItem* items, int count) {
    char dir[420], path[480];
    get_zrq_data_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s\\search-history.jsonl", dir);
    FILE* fp = fopen(path, "wb");
    if (!fp) return;
    for (int i = 0; i < count; ++i) {
        char ed[256], et[1024], es[320];
        jesc(items[i].display, ed, sizeof(ed));
        jesc(items[i].target, et, sizeof(et));
        jesc(items[i].subtext, es, sizeof(es));
        fprintf(fp, "{\"d\":\"%s\",\"t\":\"%s\",\"s\":\"%s\",\"k\":%u,\"ts\":%llu}\n",
            ed, et, es, (unsigned)items[i].kind, (unsigned long long)items[i].last_used_unix);
    }
    fclose(fp);
}

int req_history_load(ReqRecentItem* items, int max_items) {
    char dir[420], path[480];
    get_zrq_data_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s\\search-history.jsonl", dir);
    FILE* fp = fopen(path, "rb");
    if (!fp) return 0;
    char line[2048];
    int cnt = 0;
    while (cnt < max_items && fgets(line, sizeof(line), fp)) {
        ReqRecentItem it; memset(&it, 0, sizeof(it));
        if (!jget_str(line, "d", it.display, sizeof(it.display))) continue;
        if (!jget_str(line, "t", it.target, sizeof(it.target))) continue;
        jget_str(line, "s", it.subtext, sizeof(it.subtext));
        it.kind = (uint8_t)jget_u64(line, "k", 0);
        if(it.kind==REQ_KIND_URL) continue; // Older versions stored search-provider links here.
        it.last_used_unix = jget_u64(line, "ts", 0);
        items[cnt++] = it;
    }
    fclose(fp);
    return cnt;
}

void req_history_record(ReqRecentItem* items, int* count, int max_items,
                        const char* display, const char* target, const char* subtext, uint8_t kind) {
    if (!display || !display[0] || !target || !target[0]) return;
    int existing = -1;
    for (int i = 0; i < *count; ++i) {
        if (_stricmp(items[i].target, target) == 0) { existing = i; break; }
    }
    if (existing >= 0) {
        for (int i = existing; i > 0; --i) items[i] = items[i - 1];
    } else {
        int move_n = (*count < max_items) ? *count : (max_items - 1);
        for (int i = move_n; i > 0; --i) items[i] = items[i - 1];
        if (*count < max_items) (*count)++;
    }
    memset(&items[0], 0, sizeof(items[0]));
    snprintf(items[0].display, sizeof(items[0].display), "%s", display);
    snprintf(items[0].target, sizeof(items[0].target), "%s", target);
    snprintf(items[0].subtext, sizeof(items[0].subtext), "%s", subtext ? subtext : "");
    items[0].kind = kind;
    items[0].last_used_unix = now_unix_sec();
    save_history_file(items, *count);
}

void req_history_remove(ReqRecentItem* items, int* count, int idx) {
    if (idx < 0 || idx >= *count) return;
    for (int i = idx + 1; i < *count; ++i) items[i - 1] = items[i];
    (*count)--;
    save_history_file(items, *count);
}

void req_history_clear(ReqRecentItem* items, int* count) {
    (void)items;
    *count = 0;
    save_history_file(items, 0);
}

void req_fmt_relative_time(uint64_t unix_ts, char* out, size_t cap) {
    uint64_t now = now_unix_sec();
    if (unix_ts == 0 || unix_ts > now) { snprintf(out, cap, "just now"); return; }
    uint64_t diff = now - unix_ts;
    if (diff < 60) snprintf(out, cap, "just now");
    else if (diff < 3600) snprintf(out, cap, "%llu min ago", (unsigned long long)(diff / 60));
    else if (diff < 7200) snprintf(out, cap, "1 hour ago");
    else if (diff < 86400) snprintf(out, cap, "%llu hours ago", (unsigned long long)(diff / 3600));
    else if (diff < 172800) snprintf(out, cap, "1 day ago");
    else snprintf(out, cap, "%llu days ago", (unsigned long long)(diff / 86400));
}

// ============================================================================
// 3. Comprehensive Catalog: MSIX/UWP Apps + .lnk + 100+ Settings & System Tools
// ============================================================================

static const GUID LOCAL_FOLDERID_AppsFolder = { 0x1e87508d, 0x89c2, 0x42f0, { 0x8a, 0x7e, 0x64, 0x5a, 0x0f, 0x50, 0xca, 0x58 } };
static const IID  LOCAL_IID_IShellItem      = { 0x43826d1e, 0xe718, 0x42ee, { 0xbc, 0x55, 0xa1, 0xe2, 0x61, 0xc3, 0x7b, 0xfe } };
static const IID  LOCAL_IID_IShellItem2     = { 0x7e9fb0d3, 0x919f, 0x4307, { 0xab, 0x2e, 0x9b, 0x18, 0x60, 0x31, 0x0c, 0x93 } };
static const IID  LOCAL_IID_IEnumShellItems = { 0x70629033, 0xe363, 0x4a28, { 0xa5, 0x67, 0x0d, 0xb7, 0x80, 0x06, 0xe6, 0xd7 } };
static const GUID LOCAL_BHID_EnumItems      = { 0x94f60519, 0x2850, 0x4924, { 0xaa, 0x5a, 0xd1, 0x5e, 0x84, 0x86, 0x80, 0x39 } };
static const PROPERTYKEY LOCAL_PKEY_AUMID   = { { 0x9F4C2855, 0x9F79, 0x4B39, { 0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3 } }, 5 };

static void add_catalog(ReqCatalogEntry* arr, int* cnt, int max_n,
                        const char* name, const char* keywords, const char* target,
                        const char* subtitle, uint8_t kind, uint8_t sub_type) {
    if (*cnt >= max_n || !name || !name[0] || !target || !target[0]) return;
    char nlo[128]; to_lo(name, nlo, sizeof(nlo));
    for (int i = 0; i < *cnt; ++i) {
        if (strcmp(arr[i].name_lo, nlo) == 0 && arr[i].kind == kind) return;
    }
    ReqCatalogEntry* e = &arr[(*cnt)++];
    memset(e, 0, sizeof(*e));
    snprintf(e->name, sizeof(e->name), "%s", name);
    snprintf(e->name_lo, sizeof(e->name_lo), "%s", nlo);
    to_lo(keywords ? keywords : "", e->keywords_lo, sizeof(e->keywords_lo));
    snprintf(e->target, sizeof(e->target), "%s", target);
    snprintf(e->subtitle, sizeof(e->subtitle), "%s", subtitle);
    e->kind = kind;
    e->sub_type = sub_type;
}

static void scan_start_menu_lnk(ReqCatalogEntry* arr, int* cnt, int max_n, const WCHAR* dir_w, int depth) {
    if (depth > 4 || *cnt >= max_n) return;
    WCHAR pat[MAX_PATH];
    _snwprintf(pat, MAX_PATH - 1, L"%ls\\*", dir_w);
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pat, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        WCHAR full[MAX_PATH];
        _snwprintf(full, MAX_PATH - 1, L"%ls\\%ls", dir_w, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            scan_start_menu_lnk(arr, cnt, max_n, full, depth + 1);
        } else {
            size_t l = wcslen(fd.cFileName);
            if (l > 4 && _wcsicmp(fd.cFileName + l - 4, L".lnk") == 0) {
                char u8name[128] = "", u8path[512] = "";
                WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, (int)(l - 4), u8name, sizeof(u8name) - 1, NULL, NULL);
                WideCharToMultiByte(CP_UTF8, 0, full, -1, u8path, sizeof(u8path) - 1, NULL, NULL);
                if (u8name[0] && strstr(u8name, "Uninstall") == NULL && strstr(u8name, "uninstall") == NULL) {
                    add_catalog(arr, cnt, max_n, u8name, "app program desktop", u8path, "App", REQ_KIND_APP, 0);
                }
            }
        }
    } while (FindNextFileW(hf, &fd) && *cnt < max_n);
    FindClose(hf);
}

static int build_catalog(ReqCatalogEntry* entries, int max_entries, int full) {
    int cnt = 0;

    // 0. Sibling or installed Requiem Task Manager first-class entry!
    {
        WCHAR self[MAX_PATH] = L"";
        GetModuleFileNameW(NULL, self, MAX_PATH - 1);
        WCHAR* sl = wcsrchr(self, L'\\');
        if (sl) *(sl + 1) = L'\0';
        WCHAR wtm[MAX_PATH] = L"";
        _snwprintf(wtm, MAX_PATH - 1, L"%lszrq-gov-tray.exe", self);
        if (GetFileAttributesW(wtm) == INVALID_FILE_ATTRIBUTES) {
            WCHAR la[MAX_PATH] = L"";
            if (GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH - 1) > 0) {
                _snwprintf(wtm, MAX_PATH - 1, L"%ls\\Programs\\ZeroRequiem\\bin\\zrq-gov-tray.exe", la);
            }
        }
        if (wtm[0] && GetFileAttributesW(wtm) != INVALID_FILE_ATTRIBUTES) {
            char tm_path[512] = "";
            WideCharToMultiByte(CP_UTF8, 0, wtm, -1, tm_path, sizeof(tm_path) - 1, NULL, NULL);
            add_catalog(entries, &cnt, max_entries, "Requiem Task Manager",
                "taskmgr processes cpu memory gpu disk network monitor flight recorder", tm_path, "App", REQ_KIND_APP, 0);
        }
    }

    if(full) {
        // 1. Packaged MSIX/UWP + Win32 StartApps via COM FOLDERID_AppsFolder
        IShellItem* appsFolder = NULL;
        if (SUCCEEDED(SHGetKnownFolderItem(&LOCAL_FOLDERID_AppsFolder, 0, NULL, &LOCAL_IID_IShellItem, (void**)&appsFolder)) && appsFolder) {
            IEnumShellItems* enumer = NULL;
            if (SUCCEEDED(IShellItem_BindToHandler(appsFolder, NULL, &LOCAL_BHID_EnumItems, &LOCAL_IID_IEnumShellItems, (void**)&enumer)) && enumer) {
                IShellItem* item = NULL;
                ULONG fetched = 0;
                while (cnt < max_entries && IEnumShellItems_Next(enumer, 1, &item, &fetched) == S_OK && fetched == 1) {
                    IShellItem2* item2 = NULL;
                    if (SUCCEEDED(IShellItem_QueryInterface(item, &LOCAL_IID_IShellItem2, (void**)&item2)) && item2) {
                        LPWSTR wname = NULL, waumid = NULL;
                        if (SUCCEEDED(IShellItem2_GetDisplayName(item2, SIGDN_NORMALDISPLAY, &wname)) && wname) {
                            if (SUCCEEDED(IShellItem2_GetString(item2, &LOCAL_PKEY_AUMID, &waumid)) && waumid) {
                                char uname[128] = "", uaumid[384] = "", target[512] = "";
                                WideCharToMultiByte(CP_UTF8, 0, wname, -1, uname, sizeof(uname) - 1, NULL, NULL);
                                WideCharToMultiByte(CP_UTF8, 0, waumid, -1, uaumid, sizeof(uaumid) - 1, NULL, NULL);
                                snprintf(target, sizeof(target), "shell:AppsFolder\\%s", uaumid);
                                if (uname[0] && strstr(uname, "Uninstall") == NULL) {
                                    add_catalog(entries, &cnt, max_entries, uname, "app", target, "App", REQ_KIND_APP, 1);
                                }
                                CoTaskMemFree(waumid);
                            }
                            CoTaskMemFree(wname);
                        }
                        IShellItem2_Release(item2);
                    }
                    IShellItem_Release(item);
                }
                IEnumShellItems_Release(enumer);
            }
            IShellItem_Release(appsFolder);
        }

        // 2. Classic Start Menu .lnk shortcuts
        WCHAR progdata[MAX_PATH] = L"", appdata[MAX_PATH] = L"", sm[MAX_PATH];
        if (GetEnvironmentVariableW(L"ProgramData", progdata, MAX_PATH) > 0) {
            _snwprintf(sm, MAX_PATH - 1, L"%ls\\Microsoft\\Windows\\Start Menu\\Programs", progdata);
            scan_start_menu_lnk(entries, &cnt, max_entries, sm, 0);
        }
        if (GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH) > 0) {
            _snwprintf(sm, MAX_PATH - 1, L"%ls\\Microsoft\\Windows\\Start Menu\\Programs", appdata);
            scan_start_menu_lnk(entries, &cnt, max_entries, sm, 0);
        }

    }
    // 3. System Tools, Virtual Shell Folders & Control Panel Applets
    static const struct { const char* name; const char* kw; const char* target; } kSys[] = {
        { "Recycle Bin",             "trash deleted bin restore empty",               "shell:RecycleBinFolder" },
        { "This PC",                 "my computer drives volumes storage explorer",   "shell:MyComputerFolder" },
        { "Control Panel",           "cpl classic settings admin",                    "control.exe" },
        { "Downloads",               "folder downloads files",                        "shell:Downloads" },
        { "Documents",               "folder my documents files",                     "shell:Personal" },
        { "Desktop",                 "folder desktop",                                "shell:Desktop" },
        { "Pictures",                "folder photos images screenshots",              "shell:My Pictures" },
        { "Videos",                  "folder movies clips",                           "shell:My Video" },
        { "Music",                   "folder audio songs",                            "shell:My Music" },
        { "Startup Folder",          "shell:startup autostart login",                 "shell:Startup" },
        { "AppData (Roaming)",       "appdata roaming config",                        "shell:AppData" },
        { "AppData (Local)",         "localappdata cache config",                     "shell:Local AppData" },
        { "Windows Task Manager",    "taskmgr processes performance",                 "taskmgr.exe" },
        { "Device Manager",          "devmgmt drivers hardware usb pci gpu audio",    "devmgmt.msc" },
        { "Disk Management",         "diskmgmt partitions volumes format vhd",        "diskmgmt.msc" },
        { "Services",                "services.msc daemon background",                "services.msc" },
        { "Event Viewer",            "eventvwr logs crash bsod errors",               "eventvwr.msc" },
        { "Task Scheduler",          "taskschd cron scheduled tasks",                 "taskschd.msc" },
        { "Resource Monitor",        "resmon cpu memory disk network",                "resmon.exe" },
        { "Performance Monitor",     "perfmon counters etw",                          "perfmon.exe" },
        { "System Information",      "msinfo32 bios motherboard hardware specs",      "msinfo32.exe" },
        { "Registry Editor",         "regedit registry hklm hkcu",                    "regedit.exe" },
        { "Environment Variables",   "path env system variables",                     "rundll32.exe sysdm.cpl,EditEnvironmentVariables" },
        { "System Properties",       "sysdm computer name pagefile virtual memory",   "sysdm.cpl" },
        { "Sound Control Panel",     "mmsys audio playback recording devices",        "mmsys.cpl" },
        { "Network Connections",     "ncpa adapters ethernet wifi nic ip dns",        "ncpa.cpl" },
        { "Programs and Features",   "appwiz uninstall legacy programs",              "appwiz.cpl" },
        { "Power Options (Classic)", "powercfg sleep hibernate plan",                 "powercfg.cpl" },
        { "Windows Features",        "optionalfeatures wsl hyper-v sandbox",          "optionalfeatures.exe" },
        { "DirectX Diagnostic Tool", "dxdiag gpu graphics directx",                   "dxdiag.exe" },
        { "Disk Cleanup",            "cleanmgr temp free space",                      "cleanmgr.exe" },
        { "Windows Security",        "defender antivirus virus threat firewall",      "windowsdefender:" },
        { "Game Bar",                "xbox overlay capture fps",                      "ms-settings:gaming-gamebar" },
        { "Snipping Tool",           "screenshot capture screen snip",                "ms-screenclip:" },
        { "Command Prompt",          "cmd console terminal shell",                    "cmd.exe" },
        { "Windows PowerShell",      "powershell pwsh script shell",                  "powershell.exe" },
        { "Windows Terminal",        "wt terminal console",                           "wt.exe" },
        { "Notepad",                 "text editor notes",                             "notepad.exe" },
        { "Calculator",              "calc math",                                     "calc.exe" },
        { "Run",                     "run dialog win+r execute",                      "shell:::{2559a1f3-21d7-11d4-bdaf-00c04f60b9f0}" },
    };
    for (size_t i = 0; i < sizeof(kSys) / sizeof(kSys[0]); ++i) {
        add_catalog(entries, &cnt, max_entries, kSys[i].name, kSys[i].kw, kSys[i].target, "System", REQ_KIND_SYSTEM, 3);
    }

    // 4. Comprehensive Windows 11 Settings Catalog (~85 ms-settings: pages with rich keywords!)
    static const struct { const char* name; const char* kw; const char* uri; } kSet[] = {
        { "Settings",                        "windows settings home preferences",                 "ms-settings:" },
        // System
        { "Display Settings",                "monitor screen resolution refresh rate hz hdr dpi scale night light", "ms-settings:display" },
        { "Advanced Display Settings",       "refresh rate hz bit depth monitor info",            "ms-settings:display-advanced" },
        { "Graphics Settings",               "gpu hardware acceleration preferred gpu hags",      "ms-settings:display-advancedgraphics" },
        { "Night Light Settings",            "blue light warm screen color",                      "ms-settings:nightlight" },
        { "Sound & Audio Settings",          "volume speaker headphone microphone input output mixer", "ms-settings:sound" },
        { "App Volume & Device Preferences", "volume mixer per app audio",                        "ms-settings:apps-volume" },
        { "Notifications Settings",          "alerts banners toast do not disturb",               "ms-settings:notifications" },
        { "Focus / Do Not Disturb",          "focus assist quiet hours",                          "ms-settings:quiethours" },
        { "Power & Battery Settings",        "sleep screen timeout power mode performance",       "ms-settings:powersleep" },
        { "Storage Settings",                "disk space cleanup drives temp files",              "ms-settings:storagesense" },
        { "Disks & Volumes Settings",        "dev drive refs format partition mount",             "ms-settings:disksandvolumes" },
        { "Storage Spaces Settings",         "pool storage spaces mirror thin volume",            "ms-settings:storagespaces" },
        { "Nearby Sharing",                  "share files bluetooth wifi",                        "ms-settings:crossdevice" },
        { "Multitasking Settings",           "snap windows alt tab virtual desktops",             "ms-settings:multitasking" },
        { "Activation Settings",             "windows license product key",                       "ms-settings:activation" },
        { "Troubleshoot Settings",           "fix diagnose problems",                             "ms-settings:troubleshoot" },
        { "Recovery Settings",               "reset pc safe mode advanced startup",               "ms-settings:recovery" },
        { "Remote Desktop Settings",         "rdp remote access",                                 "ms-settings:remotedesktop" },
        { "Clipboard Settings",              "clipboard history win+v copy paste",                "ms-settings:clipboard" },
        { "About This PC",                   "system specs cpu ram windows version build rename", "ms-settings:about" },
        // Bluetooth & Devices
        { "Bluetooth & Devices",             "pair headphones controller wireless devices",       "ms-settings:bluetooth" },
        { "Printers & Scanners",             "print scanner queue",                               "ms-settings:printers" },
        { "Mouse Settings",                  "cursor pointer speed scroll sensitivity",           "ms-settings:mousetouchpad" },
        { "Touchpad Settings",               "trackpad gestures tap",                             "ms-settings:devices-touchpad" },
        { "Typing & Keyboard Settings",      "autocorrect spellcheck touch keyboard",             "ms-settings:typing" },
        { "USB Settings",                    "usb devices notifications",                         "ms-settings:usb" },
        { "Cameras Settings",                "webcam camera privacy",                             "ms-settings:camera" },
        { "AutoPlay Settings",               "removable drive usb autoplay",                      "ms-settings:autoplay" },
        { "Phone Link / Mobile Devices",     "android iphone mobile",                             "ms-settings:mobile-devices" },
        // Network & Internet
        { "Network & Internet Settings",     "internet connection status ethernet wifi",          "ms-settings:network-status" },
        { "Wi-Fi Settings",                  "wireless network ssid password",                    "ms-settings:network-wifi" },
        { "Ethernet Settings",               "lan cable ip dns nic speed",                        "ms-settings:network-ethernet" },
        { "VPN Settings",                    "virtual private network vpn",                       "ms-settings:network-vpn" },
        { "Mobile Hotspot Settings",         "tether share internet hotspot",                     "ms-settings:network-mobilehotspot" },
        { "Proxy Settings",                  "http proxy pac",                                    "ms-settings:network-proxy" },
        { "Airplane Mode Settings",          "wireless off flight mode",                          "ms-settings:network-airplanemode" },
        { "Advanced Network Settings",       "network reset adapters data usage",                 "ms-settings:network-advancedsettings" },
        { "Data Usage Settings",             "bandwidth network usage stats",                     "ms-settings:datausage" },
        // Personalization
        { "Personalization Settings",        "wallpaper background theme desktop",                "ms-settings:personalization" },
        { "Background & Wallpaper",          "desktop picture slideshow wallpaper",               "ms-settings:personalization-background" },
        { "Colors & Dark Mode",              "dark theme light mode accent color transparency",   "ms-settings:colors" },
        { "Themes Settings",                 "theme sound cursor",                                "ms-settings:themes" },
        { "Lock Screen Settings",            "lockscreen spotlight widgets",                      "ms-settings:lockscreen" },
        { "Start Menu Settings",             "start pinned folders recommendations",              "ms-settings:personalization-start" },
        { "Taskbar Settings",                "taskbar alignment tray icons search box widgets",   "ms-settings:taskbar" },
        { "Fonts Settings",                  "typeface install fonts cleartype",                  "ms-settings:fonts" },
        { "Dynamic Lighting",                "rgb lighting keyboard mouse",                       "ms-settings:personalization-lighting" },
        // Apps
        { "Installed Apps",                  "uninstall remove modify programs apps",             "ms-settings:appsfeatures" },
        { "Default Apps",                    "default browser pdf file association",              "ms-settings:defaultapps" },
        { "Startup Apps",                    "autostart boot login programs",                     "ms-settings:startupapps" },
        { "Optional Features",               "install features openssh",                          "ms-settings:optionalfeatures" },
        { "Video Playback Settings",         "hdr video streaming playback",                      "ms-settings:videoplayback" },
        // Accounts
        { "Accounts Settings",               "user profile microsoft account",                    "ms-settings:yourinfo" },
        { "Sign-in Options",                 "pin password windows hello fingerprint face",       "ms-settings:signinoptions" },
        { "Family & Other Users",            "add user account local admin",                      "ms-settings:otherusers" },
        // Time & Language
        { "Date & Time Settings",            "clock timezone sync ntp",                           "ms-settings:dateandtime" },
        { "Language & Region Settings",      "keyboard layout locale language",                   "ms-settings:regionlanguage" },
        // Gaming
        { "Gaming Settings",                 "xbox game bar captures",                            "ms-settings:gaming-gamebar" },
        { "Game Mode Settings",              "gaming optimization performance",                   "ms-settings:gaming-gamemode" },
        { "Captures Settings",               "game recording screenshots clip",                   "ms-settings:gaming-gamedvr" },
        // Accessibility
        { "Accessibility Settings",          "ease of access text size contrast",                 "ms-settings:easeofaccess" },
        { "Text Size Settings",              "font scaling bigger text",                          "ms-settings:easeofaccess-display" },
        { "Visual Effects Settings",         "animations transparency scrollbars",                "ms-settings:easeofaccess-visualeffects" },
        { "Mouse Pointer & Touch",           "cursor size color",                                 "ms-settings:easeofaccess-mousepointer" },
        { "Color Filters",                   "colorblind grayscale",                              "ms-settings:easeofaccess-colorfilter" },
        { "Magnifier Settings",              "zoom screen",                                       "ms-settings:easeofaccess-magnifier" },
        { "Live Captions",                   "subtitles captions audio",                          "ms-settings:easeofaccess-closedcaptioning" },
        // Privacy & Security
        { "Privacy & Security Settings",     "permissions security telemetry",                    "ms-settings:privacy" },
        { "Windows Security Settings",       "defender antivirus firewall core isolation hvci",   "ms-settings:windowsdefender" },
        { "For Developers Settings",         "developer mode sudo end task symlink",              "ms-settings:developers" },
        { "Windows Search Settings",         "search permissions indexing safe search",           "ms-settings:search" },
        { "Searching Windows (Indexer)",     "indexing options excluded folders wsearch",         "ms-settings:cortana-windowssearch" },
        { "Location Privacy",                "gps location permissions",                          "ms-settings:privacy-location" },
        { "Camera Privacy",                  "webcam permissions",                                "ms-settings:privacy-webcam" },
        { "Microphone Privacy",              "mic audio permissions",                             "ms-settings:privacy-microphone" },
        { "Diagnostics & Feedback",          "telemetry diagnostic data",                         "ms-settings:privacy-feedback" },
        { "Device Encryption / BitLocker",   "encryption bitlocker drive security",               "ms-settings:deviceencryption" },
        // Windows Update
        { "Windows Update",                  "check for updates patch upgrade reboot",            "ms-settings:windowsupdate" },
        { "Update History",                  "installed updates kb uninstall update",             "ms-settings:windowsupdate-history" },
        { "Delivery Optimization",           "update download bandwidth p2p",                     "ms-settings:delivery-optimization" },
        { "Windows Insider Program",         "canary dev beta preview build",                     "ms-settings:windowsinsider" },
    };
    for (size_t i = 0; i < sizeof(kSet) / sizeof(kSet[0]); ++i) {
        add_catalog(entries, &cnt, max_entries, kSet[i].name, kSet[i].kw, kSet[i].uri, "Windows Settings", REQ_KIND_SETTING, 2);
    }

    // 4. Requiem Arcade Game Library (%LOCALAPPDATA%\ZeroRequiem\arcade-search-index.tsv)
    {
        char zdir[420], apath[480];
        get_zrq_data_dir(zdir, sizeof(zdir));
        snprintf(apath, sizeof(apath), "%s\\arcade-search-index.tsv", zdir);
        FILE* fp = fopen(apath, "rb");
        if (fp) {
            char line[1024];
            while (fgets(line, sizeof(line), fp) && cnt < max_entries) {
                size_t L = strlen(line);
                while (L > 0 && (line[L - 1] == '\r' || line[L - 1] == '\n')) line[--L] = '\0';
                if (L == 0) continue;
                char* cols[7] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL };
                int nc = 0;
                char* p = line;
                cols[nc++] = p;
                while (*p && nc < 7) {
                    if (*p == '\t') { *p = '\0'; cols[nc++] = p + 1; }
                    p++;
                }
                if (nc < 4 || !cols[0][0] || !cols[3][0]) continue;
                char targ[256], sub[96], kw[192];
                snprintf(targ, sizeof(targ), "zrq-arcade://%s", cols[3]);
                const char* badge = (strcmp(cols[1], "PC") == 0) ? cols[2] : cols[1];
                snprintf(sub, sizeof(sub), "%s · Requiem Arcade", badge);
                snprintf(kw, sizeof(kw), "game play arcade %s %s %s", cols[1], cols[2], (nc >= 7 && cols[6]) ? cols[6] : "");
                add_catalog(entries, &cnt, max_entries, cols[0], kw, targ, sub, REQ_KIND_APP, 4);
            }
            fclose(fp);
        }
    }

    return cnt;
}

int req_catalog_builtin(ReqCatalogEntry* entries,int max_entries) {
    return build_catalog(entries,max_entries,0);
}

int req_catalog_load(ReqCatalogEntry* entries,int max_entries) {
    return build_catalog(entries,max_entries,1);
}

int req_catalog_match_score(const ReqCatalogEntry* e, const char* q_lo) {
    if (!q_lo || !q_lo[0]) return 0;
    size_t qlen = strlen(q_lo);
    if (strcmp(e->name_lo, q_lo) == 0) return 1000;
    if (strncmp(e->name_lo, q_lo, qlen) == 0) return 800;
    // Word-boundary prefix in name (e.g. "bin" matches "Recycle Bin", "mgr" / "manager" matches "Task Manager")
    const char* p = strstr(e->name_lo, q_lo);
    if (p) {
        if (p == e->name_lo || p[-1] == ' ' || p[-1] == '-' || p[-1] == '&') return 650;
        return 450;
    }
    // Multi-word check across name + keywords (e.g. "refresh rate", "dark mode", "task manager")
    char qcopy[128]; snprintf(qcopy, sizeof(qcopy), "%s", q_lo);
    int toks = 0, matched_name = 0, matched_kw = 0;
    char* tok = strtok(qcopy, " \t");
    while (tok) {
        toks++;
        if (strstr(e->name_lo, tok)) matched_name++;
        else if (strstr(e->keywords_lo, tok)) matched_kw++;
        else return 0;
        tok = strtok(NULL, " \t");
    }
    if (toks == 0) return 0;
    return matched_name * 220 + matched_kw * 140;
}

// ============================================================================
// 4. Inline Recursive-Descent Calculator (Zero External Deps, Safe & Fast!)
// ============================================================================

typedef struct { const char* p; int err; int has_op; } MathP;

static void mp_skip(MathP* m) { while (*m->p == ' ' || *m->p == '\t') m->p++; }
static double mp_expr(MathP* m);

static double mp_atom(MathP* m) {
    mp_skip(m);
    if (*m->p == '(') {
        m->p++;
        double v = mp_expr(m);
        mp_skip(m);
        if (*m->p == ')') m->p++; else m->err = 1;
        m->has_op = 1;
        return v;
    }
    if (*m->p == '-' || *m->p == '+') {
        int neg = (*m->p == '-');
        m->p++;
        double v = mp_atom(m);
        return neg ? -v : v;
    }
    if (isalpha((unsigned char)*m->p)) {
        char id[24]; int k = 0;
        while (isalpha((unsigned char)*m->p) && k < 23) id[k++] = (char)tolower((unsigned char)*m->p++);
        id[k] = '\0';
        if (strcmp(id, "pi") == 0) { m->has_op = 1; return 3.14159265358979323846; }
        if (strcmp(id, "e") == 0)  { m->has_op = 1; return 2.71828182845904523536; }
        mp_skip(m);
        if (*m->p != '(') { m->err = 1; return 0.0; }
        m->p++;
        double arg = mp_expr(m);
        mp_skip(m);
        if (*m->p == ')') m->p++; else m->err = 1;
        m->has_op = 1;
        if (strcmp(id, "sqrt") == 0)  return arg >= 0 ? sqrt(arg) : (m->err = 1, 0.0);
        if (strcmp(id, "abs") == 0)   return fabs(arg);
        if (strcmp(id, "sin") == 0)   return sin(arg);
        if (strcmp(id, "cos") == 0)   return cos(arg);
        if (strcmp(id, "tan") == 0)   return tan(arg);
        if (strcmp(id, "ln") == 0)    return arg > 0 ? log(arg) : (m->err = 1, 0.0);
        if (strcmp(id, "log") == 0)   return arg > 0 ? log10(arg) : (m->err = 1, 0.0);
        if (strcmp(id, "floor") == 0) return floor(arg);
        if (strcmp(id, "ceil") == 0)  return ceil(arg);
        if (strcmp(id, "round") == 0) return floor(arg + 0.5);
        m->err = 1; return 0.0;
    }
    if (m->p[0] == '0' && (m->p[1] == 'x' || m->p[1] == 'X')) {
        char* end = NULL;
        unsigned long long v = strtoull(m->p + 2, &end, 16);
        if (end == m->p + 2) { m->err = 1; return 0.0; }
        m->p = end; m->has_op = 1; return (double)v;
    }
    if (m->p[0] == '0' && (m->p[1] == 'b' || m->p[1] == 'B')) {
        m->p += 2;
        uint64_t v = 0; int digits = 0;
        while (*m->p == '0' || *m->p == '1') { v = (v << 1) | (uint64_t)(*m->p++ - '0'); digits++; }
        if (!digits) { m->err = 1; return 0.0; }
        m->has_op = 1; return (double)v;
    }
    if (isdigit((unsigned char)*m->p) || *m->p == '.') {
        char* end = NULL;
        double v = strtod(m->p, &end);
        if (end == m->p) { m->err = 1; return 0.0; }
        m->p = end;
        return v;
    }
    m->err = 1;
    return 0.0;
}

static double mp_pow(MathP* m) {
    double v = mp_atom(m);
    mp_skip(m);
    if (*m->p == '^') { m->p++; m->has_op = 1; v = pow(v, mp_pow(m)); }
    return v;
}

static double mp_term(MathP* m) {
    double v = mp_pow(m);
    while (!m->err) {
        mp_skip(m);
        char op = *m->p;
        if (op == '*' || op == '/' || op == '%') {
            m->p++; m->has_op = 1;
            double r = mp_pow(m);
            if (op == '*') v *= r;
            else if (op == '/') { if (r == 0.0) { m->err = 1; return 0.0; } v /= r; }
            else { if (r == 0.0) { m->err = 1; return 0.0; } v = fmod(v, r); }
        } else break;
    }
    return v;
}

static double mp_expr(MathP* m) {
    double v = mp_term(m);
    while (!m->err) {
        mp_skip(m);
        char op = *m->p;
        if (op == '+' || op == '-') {
            m->p++; m->has_op = 1;
            double r = mp_term(m);
            v = (op == '+') ? (v + r) : (v - r);
        } else break;
    }
    return v;
}

int req_eval_math(const char* expr, char* out_pretty, size_t pretty_cap, char* out_raw, size_t raw_cap) {
    if (!expr) return 0;
    while (*expr == ' ' || *expr == '\t') expr++;
    int forced = 0;
    if (*expr == '=') { forced = 1; expr++; }
    if (!*expr) return 0;
    // Reject obvious filenames/dates like "2026-12-25" or "7-zip" unless forced with '='
    if (!forced) {
        int has_digit = 0;
        for (const char* c = expr; *c; ++c) if (isdigit((unsigned char)*c)) { has_digit = 1; break; }
        if (!has_digit && strncmp(expr, "pi", 2) != 0) return 0;
    }
    MathP mp = { expr, 0, forced };
    double val = mp_expr(&mp);
    mp_skip(&mp);
    if (mp.err || *mp.p != '\0' || !mp.has_op || !isfinite(val)) return 0;

    double rounded = floor(val + (val >= 0 ? 0.5 : -0.5));
    if (fabs(val - rounded) < 1e-9 && fabs(val) < 9e15) {
        long long iv = (long long)rounded;
        snprintf(out_raw, raw_cap, "%lld", iv);
        // Add clean thousands separators for display
        char raw[64]; snprintf(raw, sizeof(raw), "%lld", iv < 0 ? -iv : iv);
        int rl = (int)strlen(raw);
        char fmt[80]; int fi = 0;
        if (iv < 0) fmt[fi++] = '-';
        for (int i = 0; i < rl && fi + 2 < (int)sizeof(fmt); ++i) {
            if (i > 0 && ((rl - i) % 3) == 0) fmt[fi++] = ',';
            fmt[fi++] = raw[i];
        }
        fmt[fi] = '\0';
        if (iv >= 0 && iv <= 0xFFFFFFFFLL && (strstr(expr, "0x") || strstr(expr, "0X") || strstr(expr, "0b"))) {
            snprintf(out_pretty, pretty_cap, "= %s  (0x%llX)", fmt, (unsigned long long)iv);
        } else {
            snprintf(out_pretty, pretty_cap, "= %s", fmt);
        }
    } else {
        snprintf(out_raw, raw_cap, "%.8g", val);
        snprintf(out_pretty, pretty_cap, "= %.8g", val);
    }
    return 1;
}

// ============================================================================
// 5. Explicit address detection
// ============================================================================

int req_looks_like_url(const char* s) {
    if (!s || !s[0]) return 0;
    if (_strnicmp(s, "http://", 7) == 0 || _strnicmp(s, "https://", 8) == 0 || _strnicmp(s, "ms-settings:", 12) == 0) return 1;
    if (strchr(s, ' ') != NULL || strchr(s, '\\') != NULL) return 0;
    const char* dot = strrchr(s, '.');
    if (!dot || dot == s) return 0;
    if (_stricmp(dot, ".com") == 0 || _stricmp(dot, ".org") == 0 || _stricmp(dot, ".net") == 0 ||
        _stricmp(dot, ".io") == 0 || _stricmp(dot, ".dev") == 0 || _stricmp(dot, ".gg") == 0 || _stricmp(dot, ".ai") == 0) return 1;
    return 0;
}

// ============================================================================
// 6. Native 32-Bit ARGB Shell Icon Cache (IShellItemImageFactory!)
// Renders crisp real MSIX/UWP icons (ChatGPT, Steam, Discord, Apple Music, Recycle Bin!)
// ============================================================================

static const IID LOCAL_IID_IShellItemImageFactory = { 0xbcc18b79, 0xba16, 0x442f, { 0x80, 0xc4, 0x8a, 0x59, 0xc3, 0x0c, 0x46, 0x3b } };

typedef struct {
    uint64_t hash;
    char     key[260];
    HBITMAP  hbmp;
    int      used;
} IconBmpSlot;

#define ICON_BMP_CAP  256u
#define ICON_BMP_MASK (ICON_BMP_CAP - 1u)
static IconBmpSlot g_icon_bmps[ICON_BMP_CAP];

static uint64_t fnv1a_ci(const char* s) {
    uint64_t h = 14695981039346656037ULL;
    for (; s && *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c >= 'A' && c <= 'Z') c += 32;
        h ^= c; h *= 1099511628211ULL;
    }
    return h;
}

static HBITMAP extract_shell_bitmap(const WCHAR* parse_name, int w, int h, int flags) {
    IShellItemImageFactory* fac = NULL;
    if (FAILED(SHCreateItemFromParsingName(parse_name, NULL, &LOCAL_IID_IShellItemImageFactory, (void**)&fac)) || !fac) {
        return NULL;
    }
    SIZE sz = { w, h };
    HBITMAP hbmp = NULL;
    HRESULT hr = IShellItemImageFactory_GetImage(fac, sz, flags, &hbmp);
    IShellItemImageFactory_Release(fac);
    return SUCCEEDED(hr) ? hbmp : NULL;
}

HBITMAP req_icon_cache_get(const char* target, uint8_t kind, int px_size) {
    if (!target || !target[0]) return NULL;
    if (kind == REQ_KIND_CALC || kind == REQ_KIND_URL || kind == REQ_KIND_CMD) return NULL;

    // For normal files (except .exe/.lnk/.ico), key cache by extension for O(1) instant speed!
    char key[260];
    if (kind == REQ_KIND_DIR || kind == REQ_KIND_DU_DIR) {
        snprintf(key, sizeof(key), "__DIR__");
    } else if (kind == REQ_KIND_SETTING) {
        snprintf(key, sizeof(key), "__SETTING__");
    } else if (kind == REQ_KIND_FILE || kind == REQ_KIND_DU_FILE) {
        const char* dot = strrchr(target, '.');
        if (dot && _stricmp(dot, ".exe") != 0 && _stricmp(dot, ".lnk") != 0 && _stricmp(dot, ".ico") != 0 && strlen(dot) < 16) {
            snprintf(key, sizeof(key), "ext:%s", dot);
        } else {
            snprintf(key, sizeof(key), "%.255s", target);
        }
    } else {
        snprintf(key, sizeof(key), "%.255s", target);
    }

    uint64_t h = fnv1a_ci(key);
    size_t idx = (size_t)(h & ICON_BMP_MASK);
    for (int p = 0; p < 16; ++p) {
        IconBmpSlot* s = &g_icon_bmps[(idx + (size_t)p) & ICON_BMP_MASK];
        if (s->used && s->hash == h && _stricmp(s->key, key) == 0) return s->hbmp;
        if (!s->used) {
            s->used = 1; s->hash = h; snprintf(s->key, sizeof(s->key), "%s", key);
            WCHAR wpath[512] = L"";
            if (kind == REQ_KIND_SETTING) {
                wcscpy(wpath, L"shell:AppsFolder\\windows.immersivecontrolpanel_cw5n1h2txyewy!microsoft.windows.immersivecontrolpanel");
            } else if (kind == REQ_KIND_DIR || kind == REQ_KIND_DU_DIR) {
                GetWindowsDirectoryW(wpath, 511);
            } else {
                // Handle "rundll32.exe ..." or bare exe names like "devmgmt.msc" / "control.exe"
                char clean[512]; snprintf(clean, sizeof(clean), "%s", target);
                if (strncmp(clean, "shell:", 6) != 0 && strchr(clean, '\\') == NULL) {
                    char* sp = strchr(clean, ' '); if (sp) *sp = '\0';
                    WCHAR sysdir[MAX_PATH], wclean[260];
                    GetSystemDirectoryW(sysdir, MAX_PATH - 1);
                    MultiByteToWideChar(CP_UTF8, 0, clean, -1, wclean, 259);
                    _snwprintf(wpath, 511, L"%ls\\%ls", sysdir, wclean);
                } else {
                    MultiByteToWideChar(CP_UTF8, 0, clean, -1, wpath, 511);
                }
            }
            s->hbmp = extract_shell_bitmap(wpath, px_size, px_size, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK);
            return s->hbmp;
        }
    }
    return NULL;
}

void req_icon_cache_clear(void) {
    for (size_t i = 0; i < ICON_BMP_CAP; ++i) {
        if (g_icon_bmps[i].hbmp) { DeleteObject(g_icon_bmps[i].hbmp); g_icon_bmps[i].hbmp = NULL; }
        g_icon_bmps[i].used = 0;
    }
}

void req_draw_argb_bitmap(HDC dst, HBITMAP hbmp, int dx, int dy, int dw, int dh) {
    if (!hbmp || dw <= 0 || dh <= 0) return;
    BITMAP bm;
    if (!GetObjectW(hbmp, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0) return;
    HDC src = CreateCompatibleDC(dst);
    HGDIOBJ old = SelectObject(src, hbmp);
    if (bm.bmBitsPixel == 32) {
        BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        AlphaBlend(dst, dx, dy, dw, dh, src, 0, 0, bm.bmWidth, bm.bmHeight, bf);
    } else {
        SetStretchBltMode(dst, HALFTONE);
        StretchBlt(dst, dx, dy, dw, dh, src, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
    }
    SelectObject(src, old);
    DeleteDC(src);
}

// ============================================================================
// 7. Tiny Self-Contained RFC 1951 Inflate + OOXML (.docx/.xlsx/.pptx) Text Extractor
// ============================================================================

typedef struct {
    const uint8_t* src; size_t slen, spos;
    uint32_t bitbuf; int bitcnt;
} BitR;

static uint32_t br_bits(BitR* b, int n) {
    while (b->bitcnt < n) {
        uint8_t byte = (b->spos < b->slen) ? b->src[b->spos++] : 0;
        b->bitbuf |= (uint32_t)byte << b->bitcnt;
        b->bitcnt += 8;
    }
    uint32_t v = b->bitbuf & ((1u << n) - 1u);
    b->bitbuf >>= n;
    b->bitcnt -= n;
    return v;
}

typedef struct { uint16_t cnt[16]; uint16_t sym[288]; } Huff;

static int huff_build(Huff* h, const uint8_t* lens, int n) {
    memset(h->cnt, 0, sizeof(h->cnt));
    for (int i = 0; i < n; ++i) if (lens[i] < 16) h->cnt[lens[i]]++;
    h->cnt[0] = 0;
    uint16_t off[16]; off[0] = 0;
    for (int i = 1; i < 16; ++i) off[i] = (uint16_t)(off[i - 1] + h->cnt[i - 1]);
    for (int i = 0; i < n; ++i) if (lens[i] > 0 && lens[i] < 16) h->sym[off[lens[i]]++] = (uint16_t)i;
    return 1;
}

static int huff_dec(BitR* b, const Huff* h) {
    int code = 0, first = 0, idx = 0;
    for (int len = 1; len <= 15; ++len) {
        code |= (int)br_bits(b, 1);
        int c = h->cnt[len];
        if (code - c < first) return h->sym[idx + (code - first)];
        idx += c; first = (first + c) << 1; code <<= 1;
    }
    return -1;
}

static size_t tiny_inflate(const uint8_t* in, size_t in_len, uint8_t* out, size_t out_cap) {
    static const uint16_t lbase[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const uint8_t  lext[29]  = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const uint16_t dbase[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const uint8_t  dext[30]  = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    static const uint8_t  clord[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};

    BitR br = { in, in_len, 0, 0, 0 };
    size_t op = 0;
    int bfinal = 0;
    while (!bfinal && op < out_cap) {
        bfinal = (int)br_bits(&br, 1);
        uint32_t btype = br_bits(&br, 2);
        if (btype == 0) {
            br.bitbuf = 0; br.bitcnt = 0;
            if (br.spos + 4 > br.slen) break;
            uint16_t len = (uint16_t)(br.src[br.spos] | (br.src[br.spos + 1] << 8));
            br.spos += 4;
            for (uint16_t i = 0; i < len && br.spos < br.slen && op < out_cap; ++i) out[op++] = br.src[br.spos++];
        } else if (btype == 1 || btype == 2) {
            Huff lh, dh;
            uint8_t lens[320];
            if (btype == 1) {
                for (int i = 0; i <= 143; ++i) lens[i] = 8;
                for (int i = 144; i <= 255; ++i) lens[i] = 9;
                for (int i = 256; i <= 279; ++i) lens[i] = 7;
                for (int i = 280; i <= 287; ++i) lens[i] = 8;
                huff_build(&lh, lens, 288);
                for (int i = 0; i < 30; ++i) lens[i] = 5;
                huff_build(&dh, lens, 30);
            } else {
                int hlit = (int)br_bits(&br, 5) + 257;
                int hdist = (int)br_bits(&br, 5) + 1;
                int hclen = (int)br_bits(&br, 4) + 4;
                uint8_t cl[19]; memset(cl, 0, sizeof(cl));
                for (int i = 0; i < hclen; ++i) cl[clord[i]] = (uint8_t)br_bits(&br, 3);
                Huff ch; huff_build(&ch, cl, 19);
                int idx = 0, tot = hlit + hdist;
                if (tot > 320) return op;
                while (idx < tot) {
                    int s = huff_dec(&br, &ch);
                    if (s < 0) return op;
                    if (s < 16) lens[idx++] = (uint8_t)s;
                    else if (s == 16) {
                        int rep = (int)br_bits(&br, 2) + 3;
                        uint8_t prev = idx > 0 ? lens[idx - 1] : 0;
                        while (rep-- > 0 && idx < tot) lens[idx++] = prev;
                    } else if (s == 17) {
                        int rep = (int)br_bits(&br, 3) + 3;
                        while (rep-- > 0 && idx < tot) lens[idx++] = 0;
                    } else {
                        int rep = (int)br_bits(&br, 7) + 11;
                        while (rep-- > 0 && idx < tot) lens[idx++] = 0;
                    }
                }
                huff_build(&lh, lens, hlit);
                huff_build(&dh, lens + hlit, hdist);
            }
            while (op < out_cap) {
                int sym = huff_dec(&br, &lh);
                if (sym < 0 || sym == 256) break;
                if (sym < 256) out[op++] = (uint8_t)sym;
                else {
                    int li = sym - 257; if (li >= 29) return op;
                    size_t mlen = lbase[li] + br_bits(&br, lext[li]);
                    int di = huff_dec(&br, &dh); if (di < 0 || di >= 30) return op;
                    size_t dist = dbase[di] + br_bits(&br, dext[di]);
                    if (dist == 0 || dist > op) return op;
                    while (mlen-- > 0 && op < out_cap) { out[op] = out[op - dist]; op++; }
                }
            }
        } else break;
    }
    return op;
}

static void strip_xml_to_text(const uint8_t* xml, size_t len, char* out, size_t cap) {
    size_t j = 0;
    int in_tag = 0, last_space = 1;
    for (size_t i = 0; i < len && j + 2 < cap; ++i) {
        char c = (char)xml[i];
        if (c == '<') {
            in_tag = 1;
            // Paragraph/row breaks -> newline
            if (i + 4 < len && (strncmp((const char*)xml + i, "</w:p", 5) == 0 || strncmp((const char*)xml + i, "</a:p", 5) == 0 || strncmp((const char*)xml + i, "</si>", 5) == 0)) {
                if (j > 0 && out[j - 1] != '\n') out[j++] = '\n';
                last_space = 1;
            }
            continue;
        }
        if (in_tag) { if (c == '>') in_tag = 0; continue; }
        if (c == '&') {
            if (i + 4 < len && strncmp((const char*)xml + i, "&amp;", 5) == 0)  { out[j++] = '&'; i += 4; last_space = 0; continue; }
            if (i + 3 < len && strncmp((const char*)xml + i, "&lt;", 4) == 0)   { out[j++] = '<'; i += 3; last_space = 0; continue; }
            if (i + 3 < len && strncmp((const char*)xml + i, "&gt;", 4) == 0)   { out[j++] = '>'; i += 3; last_space = 0; continue; }
            if (i + 5 < len && strncmp((const char*)xml + i, "&quot;", 6) == 0) { out[j++] = '"'; i += 5; last_space = 0; continue; }
            if (i + 5 < len && strncmp((const char*)xml + i, "&apos;", 6) == 0) { out[j++] = '\''; i += 5; last_space = 0; continue; }
        }
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        if (c == ' ') { if (!last_space) { out[j++] = ' '; last_space = 1; } }
        else if ((unsigned char)c >= 0x20) { out[j++] = c; last_space = 0; }
    }
    out[j] = '\0';
}

static int extract_ooxml_preview(const WCHAR* wpath, char* out, size_t cap) {
    HANDLE hf = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER fsz; GetFileSizeEx(hf, &fsz);
    if (fsz.QuadPart < 30 || fsz.QuadPart > 16 * 1024 * 1024) { CloseHandle(hf); return 0; }
    size_t len = (size_t)fsz.QuadPart;
    uint8_t* zbuf = (uint8_t*)malloc(len);
    if (!zbuf) { CloseHandle(hf); return 0; }
    DWORD rd = 0;
    BOOL ok = ReadFile(hf, zbuf, (DWORD)len, &rd, NULL);
    CloseHandle(hf);
    if (!ok || rd < 30) { free(zbuf); return 0; }

    // Walk ZIP local file headers looking for word/document.xml, xl/sharedStrings.xml, or ppt/slides/slide1.xml
    int extracted = 0;
    size_t pos = 0;
    while (pos + 30 <= rd) {
        if (zbuf[pos] != 'P' || zbuf[pos + 1] != 'K' || zbuf[pos + 2] != 3 || zbuf[pos + 3] != 4) break;
        uint16_t method = (uint16_t)(zbuf[pos + 8] | (zbuf[pos + 9] << 8));
        uint32_t csz = (uint32_t)zbuf[pos + 18] | ((uint32_t)zbuf[pos + 19] << 8) | ((uint32_t)zbuf[pos + 20] << 16) | ((uint32_t)zbuf[pos + 21] << 24);
        uint16_t nlen = (uint16_t)(zbuf[pos + 26] | (zbuf[pos + 27] << 8));
        uint16_t elen = (uint16_t)(zbuf[pos + 28] | (zbuf[pos + 29] << 8));
        size_t data_off = pos + 30 + nlen + elen;
        if (data_off > rd) break;
        char fname[128] = "";
        size_t cp = nlen < 127 ? nlen : 127;
        memcpy(fname, zbuf + pos + 30, cp); fname[cp] = '\0';

        int want = (_stricmp(fname, "word/document.xml") == 0 ||
                    _stricmp(fname, "xl/sharedStrings.xml") == 0 ||
                    _stricmp(fname, "ppt/slides/slide1.xml") == 0);
        if (want && (method == 0 || method == 8)) {
            size_t avail = (csz > 0 && data_off + csz <= rd) ? csz : (rd - data_off);
            if (avail > 512 * 1024) avail = 512 * 1024;
            if (method == 0) {
                strip_xml_to_text(zbuf + data_off, avail, out, cap);
                extracted = (out[0] != '\0');
            } else {
                uint8_t* ubuf = (uint8_t*)malloc(65536);
                if (ubuf) {
                    size_t ulen = tiny_inflate(zbuf + data_off, avail, ubuf, 65535);
                    if (ulen > 0) {
                        strip_xml_to_text(ubuf, ulen, out, cap);
                        extracted = (out[0] != '\0');
                    }
                    free(ubuf);
                }
            }
            if (extracted) break;
        }
        if (csz == 0) break; // data-descriptor streaming entry without Central Directory scan
        pos = data_off + csz;
    }
    free(zbuf);
    return extracted;
}

// ============================================================================
// 8. Rich Preview Loader (Shell Thumbnails + IPropertyStore Metadata + Text)
// ============================================================================

static void append_prop(IPropertyStore* ps, const PROPERTYKEY* pk, const char* label, char* out, size_t cap, size_t* pos) {
    PROPVARIANT pv; PropVariantInit(&pv);
    if (SUCCEEDED(IPropertyStore_GetValue(ps, pk, &pv)) && pv.vt != VT_EMPTY) {
        WCHAR wv[160] = L"";
        if (SUCCEEDED(PropVariantToString(&pv, wv, 159)) && wv[0]) {
            char u8[192] = "";
            WideCharToMultiByte(CP_UTF8, 0, wv, -1, u8, sizeof(u8) - 1, NULL, NULL);
            if (u8[0] && *pos + strlen(label) + strlen(u8) + 8 < cap) {
                *pos += (size_t)snprintf(out + *pos, cap - *pos, "%s: %s\n", label, u8);
            }
        }
    }
    PropVariantClear(&pv);
}

static int is_thumb_ext(const char* p) {
    const char* d = strrchr(p, '.');
    if (!d) return 0;
    static const char* kExts[] = { ".png", ".jpg", ".jpeg", ".webp", ".bmp", ".gif", ".ico", ".tif", ".tiff", ".pdf", ".mp4", ".mkv", ".mov", ".avi", ".docx", ".pptx" };
    for (size_t i = 0; i < sizeof(kExts) / sizeof(kExts[0]); ++i) if (_stricmp(d, kExts[i]) == 0) return 1;
    return 0;
}

static int is_ooxml_ext(const char* p) {
    const char* d = strrchr(p, '.');
    if (!d) return 0;
    return (_stricmp(d, ".docx") == 0 || _stricmp(d, ".xlsx") == 0 || _stricmp(d, ".pptx") == 0);
}

void req_rich_preview_free(ReqRichPreview* p) {
    if (!p) return;
    if (p->thumb_bmp) { DeleteObject(p->thumb_bmp); p->thumb_bmp = NULL; }
    memset(p, 0, sizeof(*p));
}

void req_rich_preview_load(const char* target, uint8_t kind, int max_thumb_w, int max_thumb_h,
                           const char* svc_text_opt, int svc_is_bin, uint64_t svc_sz, uint32_t svc_mt,
                           ReqRichPreview* out) {
    req_rich_preview_free(out);
    if (!target || !target[0]) return;
    out->file_size = svc_sz;
    out->mtime_unix = svc_mt;
    out->is_binary = svc_is_bin;

    if (kind != REQ_KIND_FILE && kind != REQ_KIND_DU_FILE) return;

    WCHAR wpath[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, target, -1, wpath, 1023) <= 0) return;

    // Fill local size/mtime if service didn't provide it (e.g., live v1 ZrqFindSvc fallback!)
    if (out->file_size == 0) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad)) {
            out->file_size = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
            uint64_t ft = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
            if (ft > 116444736000000000ULL) out->mtime_unix = (uint32_t)((ft - 116444736000000000ULL) / 10000000ULL);
        }
    }

    // 1. Native Windows Shell Thumbnail for images, PDFs, videos, Office docs!
    if (is_thumb_ext(target)) {
        HBITMAP tb = extract_shell_bitmap(wpath, max_thumb_w, max_thumb_h, SIIGBF_THUMBNAILONLY | SIIGBF_RESIZETOFIT);
        if (tb) {
            BITMAP bm;
            if (GetObjectW(tb, sizeof(bm), &bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
                out->thumb_bmp = tb;
                out->thumb_w = bm.bmWidth;
                out->thumb_h = bm.bmHeight;
            } else DeleteObject(tb);
        }
    }

    // 2. Native Windows Shell IPropertyStore Metadata (EXIF, Audio, Video, Document properties!)
    static const IID IID_IPropStore = { 0x886d8eeb, 0x8cf2, 0x4446, { 0x8d, 0x02, 0xcd, 0xba, 0x1d, 0xbd, 0xcf, 0x99 } };
    IPropertyStore* ps = NULL;
    if (SUCCEEDED(SHGetPropertyStoreFromParsingName(wpath, NULL, GPS_DEFAULT, &IID_IPropStore, (void**)&ps)) && ps) {
        size_t pos = 0;
        append_prop(ps, &PKEY_Image_Dimensions, "Dimensions", out->meta_lines, sizeof(out->meta_lines), &pos);
        append_prop(ps, &PKEY_Photo_CameraModel,"Camera",     out->meta_lines, sizeof(out->meta_lines), &pos);
        append_prop(ps, &PKEY_Title,            "Title",      out->meta_lines, sizeof(out->meta_lines), &pos);
        append_prop(ps, &PKEY_Author,           "Author",     out->meta_lines, sizeof(out->meta_lines), &pos);
        append_prop(ps, &PKEY_Music_Artist,     "Artist",     out->meta_lines, sizeof(out->meta_lines), &pos);
        append_prop(ps, &PKEY_Music_AlbumTitle, "Album",      out->meta_lines, sizeof(out->meta_lines), &pos);
        append_prop(ps, &PKEY_Document_PageCount,"Pages",     out->meta_lines, sizeof(out->meta_lines), &pos);
        append_prop(ps, &PKEY_Document_WordCount,"Words",     out->meta_lines, sizeof(out->meta_lines), &pos);
        IPropertyStore_Release(ps);
    }

    // 3. Document / Text Body:
    if (is_ooxml_ext(target)) {
        if (extract_ooxml_preview(wpath, out->text_body, sizeof(out->text_body))) {
            out->is_binary = 0;
            return;
        }
    }
    if (svc_text_opt && svc_text_opt[0]) {
        snprintf(out->text_body, sizeof(out->text_body), "%s", svc_text_opt);
        return;
    }
    // Caller-context bounded local text read fallback (when live ZrqFindSvc is still v1!)
    if (!is_thumb_ext(target) && out->file_size > 0 && out->file_size <= 32 * 1024 * 1024) {
        HANDLE hf = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf != INVALID_HANDLE_VALUE) {
            uint8_t raw[3600];
            DWORD rd = 0;
            if (ReadFile(hf, raw, sizeof(raw) - 1, &rd, NULL) && rd > 0) {
                int nul = 0;
                for (DWORD i = 0; i < rd && i < 512; ++i) if (raw[i] == 0) { nul = 1; break; }
                if (!nul) {
                    raw[rd] = '\0';
                    snprintf(out->text_body, sizeof(out->text_body), "%s", (const char*)raw);
                    out->is_binary = 0;
                } else out->is_binary = 1;
            }
            CloseHandle(hf);
        }
    }
}

// The live service returns hidden items along with ordinary results. Inspect only
// returned local paths, under the caller's token. Cache siblings for one query.
int req_path_hidden(ReqVisibility *cache,const char *path) {
    if(!path || !path[0] || path[1]!=':' || path[2]!='\\') return 0;
    WCHAR full[4100]=L"\\\\?\\";
    if(!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path,-1,full+4,4096)) return 1;
    // Walk from the drive outwards. A hidden ancestor rules out the entire
    // subtree. Reuse only complete, case-sensitive components of the last walk.
    size_t common=0;
    while(full[common] && full[common]==cache->parent[common]) ++common;
    if(common && !cache->parent[common] && (!full[common] || full[common]==L'\\')) {
        if(cache->hidden || !full[common]) return cache->hidden;
    }
    for(size_t i=7;;++i) {
        WCHAR end=full[i];
        if(end && end!=L'\\') continue;
        if(i>common || (i==common && cache->parent[i])) {
            full[i]=0;
            DWORD attr=GetFileAttributesW(full);
            if(attr==INVALID_FILE_ATTRIBUTES || (attr&FILE_ATTRIBUTE_HIDDEN)) {
                wcscpy(cache->parent,full);
                return cache->hidden=1;
            }
            full[i]=end;
        }
        if(!end) break;
    }
    wcscpy(cache->parent,full);
    return cache->hidden=0;
}
