#include "../../wb_native/c/path.h"
#include "../../wb_native/c/theme.h"
// WinBlood Disk — Narrow Win32 Tree Scanner, Integrated Space Cleanup & Interactive Treemap UI (`wb_disk_*`)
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
#include <ctype.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

static uint64_t filetime_to_unix(const FILETIME* ft) {
    uint64_t v = ((uint64_t)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    return (v > 116444736000000000ULL) ? ((v - 116444736000000000ULL) / 10000000ULL) : 0;
}

static uint64_t now_unix_sec(void) {
    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    return filetime_to_unix(&ft);
}

static int is_onedrive_wide(const WCHAR* name) {
    if (!name || !name[0]) return 0;
    if (_wcsnicmp(name, L"OneDrive", 8) == 0) return 1;
    return 0;
}

static int is_system_skip_dir(const WCHAR* name) {
    return _wcsicmp(name, L"Users") == 0 ||
           _wcsicmp(name, L"ProgramData") == 0 ||
           _wcsicmp(name, L"Windows") == 0 ||
           _wcsicmp(name, L"Program Files") == 0 ||
           _wcsicmp(name, L"Program Files (x86)") == 0 ||
           _wcsicmp(name, L"$Recycle.Bin") == 0 ||
           _wcsicmp(name, L"System Volume Information") == 0 ||
           _wcsicmp(name, L"WinSxS") == 0 ||
           is_onedrive_wide(name);
}

static void sum_subtree_mtime(const WCHAR* dir, uint64_t* out_bytes, uint64_t* out_files, uint64_t* out_mtime, int depth) {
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
        if (out_mtime) {
            uint64_t mt = filetime_to_unix(&fd.ftLastWriteTime);
            if (mt > *out_mtime) *out_mtime = mt;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            WCHAR sub[1080];
            if(L+wcslen(fd.cFileName)+2>=1079) continue;
            if (L > 0 && dir[L - 1] == L'\\') _snwprintf(sub, 1079, L"%ls%ls", dir, fd.cFileName);
            else _snwprintf(sub, 1079, L"%ls\\%ls", dir, fd.cFileName);
            sub[1079] = L'\0';
            if(wb_extend(sub,1080)) sum_subtree_mtime(sub, out_bytes, out_files, out_mtime, depth + 1);
        } else {
            *out_bytes += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            *out_files += 1;
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

static void sum_subtree(const WCHAR* dir, uint64_t* out_bytes, uint64_t* out_files, int depth) {
    sum_subtree_mtime(dir, out_bytes, out_files, NULL, depth);
}

static void record_child(const char *name,const char *path,uint64_t bytes,uint64_t files,int is_dir);

int32_t wb_disk_scan_children_tsv(const uint8_t* root_u8, size_t rlen, uint8_t* out_buf, size_t out_cap) {
    if (!root_u8 || rlen == 0 || (out_buf && out_cap < 32)) return 0;
    char root[4096]; if(rlen>=sizeof(root)) return 0; size_t n=rlen;
    memcpy(root, root_u8, n); root[n] = '\0';
    WCHAR wroot[1024], wpat[1060];
    if (utf8_to_wide_ext(root,wroot,1024) <= 0) return 0;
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
        char un[780], ufull[4878];
        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, un, sizeof(un) - 1, NULL, NULL) <= 0) continue;
        snprintf(ufull, sizeof(ufull), "%s%s%s", root, (root[strlen(root) - 1] == '\\') ? "" : "\\", un);
        uint64_t b = 0, fc = 0;
        int is_d = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
        if (is_d) {
            WCHAR sub[1080];
            if(L+wcslen(fd.cFileName)+2>=1079) continue;
            if (L > 0 && wroot[L - 1] == L'\\') _snwprintf(sub, 1079, L"%ls%ls", wroot, fd.cFileName);
            else _snwprintf(sub, 1079, L"%ls\\%ls", wroot, fd.cFileName);
            sub[1079] = L'\0';
            if(wb_extend(sub,1080)) sum_subtree(sub, &b, &fc, 1);
        } else {
            b = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            fc = 1;
        }
        if (!dst) {
            record_child(un,ufull,b,fc,is_d);
            continue;
        }
        if (pos + strlen(un) + strlen(ufull) + 64 >= out_cap) break;
        pos += (size_t)snprintf(dst + pos, out_cap - pos, "%s\t%s\t%llu\t%llu\t%d\n",
            un, ufull, (unsigned long long)b, (unsigned long long)fc, is_d);
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
    if(dst) dst[pos] = '\0';
    return (int32_t)pos;
}

// ============================================================================
// Narrow Win32 Space Management Helpers (Recycle Bin, Cleanup Scanner, Steam, Safe Recycle)
// ============================================================================

int32_t wb_disk_query_recycle_bin(uint8_t* out_buf, size_t out_cap) {
    if (!out_buf || out_cap < 64) return 0;
    DWORD drives = GetLogicalDrives();
    char* dst = (char*)out_buf;
    size_t pos = 0;
    for (int d = 0; d < 26; ++d) {
        if (!(drives & (1u << d))) continue;
        WCHAR root[4] = { (WCHAR)(L'A' + d), L':', L'\\', L'\0' };
        if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
        SHQUERYRBINFO info;
        memset(&info, 0, sizeof(info));
        info.cbSize = sizeof(info);
        if (SUCCEEDED(SHQueryRecycleBinW(root, &info))) {
            char dl = (char)('A' + d);
            int n = snprintf(dst + pos, out_cap - pos,
                "recycle_bin\t%c:\\$Recycle.Bin\tDrive %c: Recycle Bin\t%llu\t%llu\t0\t\n",
                dl, dl, (unsigned long long)info.i64Size, (unsigned long long)info.i64NumItems);
            if (n > 0 && pos + (size_t)n < out_cap) pos += (size_t)n;
        }
    }
    dst[pos] = '\0';
    return (int32_t)pos;
}

int32_t wb_disk_steam_root(uint8_t* out_buf, size_t out_cap) {
    if (!out_buf || out_cap < 16) return 0;
    WCHAR wval[512] = L"";
    DWORD cb = sizeof(wval);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath",
                     RRF_RT_REG_SZ, NULL, wval, &cb) != ERROR_SUCCESS) {
        return 0;
    }
    for (WCHAR* p = wval; *p; ++p) if (*p == L'/') *p = L'\\';
    int n = WideCharToMultiByte(CP_UTF8, 0, wval, -1, (char*)out_buf, (int)out_cap, NULL, NULL);
    return (n > 1) ? (n - 1) : 0;
}

int32_t wb_disk_dir_stats(const uint8_t* path_u8, size_t plen, uint64_t* out_bytes, size_t blen, uint64_t* out_files, size_t flen) {
    if (!path_u8 || plen == 0 || !out_bytes || blen < 1 || !out_files || flen < 1) return 0;
    char p[4096];
    if (plen >= sizeof(p)) return 0;
    memcpy(p, path_u8, plen); p[plen] = '\0';
    WCHAR wp[1024];
    if (utf8_to_wide_ext(p, wp, 1024) <= 0) return 0;
    DWORD attr = GetFileAttributesW(wp);
    if (attr == INVALID_FILE_ATTRIBUTES) return 0;
    uint64_t b = 0, f = 0;
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        sum_subtree(wp, &b, &f, 0);
    } else {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(wp, GetFileExInfoStandard, &fad)) {
            b = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
            f = 1;
        }
    }
    out_bytes[0] = b;
    out_files[0] = f;
    return 1;
}

static int is_nested_git_worktree_dir(const WCHAR* sub_dir) {
    WCHAR git_p[1088];
    size_t L = wcslen(sub_dir);
    if (L + 6 >= 1087) return 0;
    _snwprintf(git_p, 1087, (L > 0 && sub_dir[L - 1] == L'\\') ? L"%ls.git" : L"%ls\\.git", sub_dir);
    git_p[1087] = L'\0';
    DWORD a = GetFileAttributesW(git_p);
    return (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT));
}

static void sum_subtree_physical(
    const WCHAR* dir,
    uint64_t* out_logical,
    uint64_t* out_physical,
    uint64_t* out_unique_physical,
    uint64_t* out_hardlink_bytes,
    uint64_t* out_files,
    uint64_t* out_sparse_files,
    uint64_t* out_mtime,
    int depth
) {
    if (depth > 20) return;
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
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (out_mtime) {
            uint64_t mt = filetime_to_unix(&fd.ftLastWriteTime);
            if (mt > *out_mtime) *out_mtime = mt;
        }
        WCHAR sub[1080];
        if (L + wcslen(fd.cFileName) + 2 >= 1079) continue;
        if (L > 0 && dir[L - 1] == L'\\') _snwprintf(sub, 1079, L"%ls%ls", dir, fd.cFileName);
        else _snwprintf(sub, 1079, L"%ls\\%ls", dir, fd.cFileName);
        sub[1079] = L'\0';
        if (!wb_extend(sub, 1080)) continue;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            // Avoid double-counting nested linked worktrees inside this worktree!
            if (is_nested_git_worktree_dir(sub)) continue;
            sum_subtree_physical(sub, out_logical, out_physical, out_unique_physical, out_hardlink_bytes, out_files, out_sparse_files, out_mtime, depth + 1);
        } else {
            uint64_t logical = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            *out_logical += logical;
            *out_files += 1;
            uint64_t alloc = logical;
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_SPARSE_FILE | FILE_ATTRIBUTE_COMPRESSED)) {
                *out_sparse_files += 1;
                DWORD hi = 0;
                DWORD lo = GetCompressedFileSizeW(sub, &hi);
                if (lo != INVALID_FILE_SIZE || GetLastError() == NO_ERROR) {
                    alloc = ((uint64_t)hi << 32) | lo;
                }
            }
            *out_physical += alloc;
            if (alloc > 0) {
                int shared = 0;
                HANDLE fh = CreateFileW(sub, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
                if (fh != INVALID_HANDLE_VALUE) {
                    BY_HANDLE_FILE_INFORMATION fi;
                    if (GetFileInformationByHandle(fh, &fi) && fi.nNumberOfLinks > 1) {
                        shared = 1;
                    }
                    CloseHandle(fh);
                }
                if (shared) *out_hardlink_bytes += alloc;
                else *out_unique_physical += alloc;
            }
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

int32_t wb_disk_dir_usage_physical(
    const uint8_t* path_u8, size_t plen,
    uint64_t* out_stats, size_t slen
) {
    // out_stats[0]=logical, [1]=physical, [2]=unique_physical, [3]=hardlink_bytes, [4]=files, [5]=sparse_files, [6]=mtime
    if (!path_u8 || plen == 0 || !out_stats || slen < 7) return 0;
    char p[4096];
    if (plen >= sizeof(p)) return 0;
    memcpy(p, path_u8, plen); p[plen] = '\0';
    WCHAR wp[1024];
    if (utf8_to_wide_ext(p, wp, 1024) <= 0) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(wp, GetFileExInfoStandard, &fad)) return 0;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return 0;
    uint64_t logical = 0, physical = 0, uniq = 0, hlink = 0, files = 0, sparse = 0;
    uint64_t mt = filetime_to_unix(&fad.ftLastWriteTime);
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        sum_subtree_physical(wp, &logical, &physical, &uniq, &hlink, &files, &sparse, &mt, 0);
    } else {
        logical = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        physical = logical;
        uniq = logical;
        files = 1;
    }
    out_stats[0] = logical;
    out_stats[1] = physical;
    out_stats[2] = uniq;
    out_stats[3] = hlink;
    out_stats[4] = files;
    out_stats[5] = sparse;
    out_stats[6] = mt;
    return 1;
}

int32_t wb_disk_dir_stats_mtime(
    const uint8_t* path_u8, size_t plen,
    uint64_t* out_bytes, size_t blen,
    uint64_t* out_files, size_t flen,
    uint64_t* out_mtime, size_t mlen
) {
    if (!path_u8 || plen == 0 || !out_bytes || blen < 1 || !out_files || flen < 1 || !out_mtime || mlen < 1) return 0;
    char p[4096];
    if (plen >= sizeof(p)) return 0;
    memcpy(p, path_u8, plen); p[plen] = '\0';
    WCHAR wp[1024];
    if (utf8_to_wide_ext(p, wp, 1024) <= 0) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(wp, GetFileExInfoStandard, &fad)) return 0;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return 0;
    uint64_t b = 0, f = 0, mt = filetime_to_unix(&fad.ftLastWriteTime);
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        sum_subtree_mtime(wp, &b, &f, &mt, 0);
    } else {
        b = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        f = 1;
    }
    out_bytes[0] = b;
    out_files[0] = f;
    out_mtime[0] = mt;
    return 1;
}

int32_t wb_disk_is_reparse(const uint8_t* path_u8, size_t plen) {
    if (!path_u8 || plen < 3 || plen >= 4 * MAX_PATH || memchr(path_u8, 0, plen)) return -1;
    WCHAR path[MAX_PATH];
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)path_u8, (int)plen, path, MAX_PATH - 2);
    if (n < 3 || path[1] != L':') return -1;
    for (int i = 0; i < n; ++i) if (path[i] == L'/') path[i] = L'\\';
    path[n] = 0;
    if (n == 3 && path[2] == L'\\') {
        DWORD attr = GetFileAttributesW(path);
        if (attr == INVALID_FILE_ATTRIBUTES) return -1;
        return (attr & FILE_ATTRIBUTE_REPARSE_POINT) ? 1 : 0;
    }
    WCHAR* part = path + 3;
    for (WCHAR* end = part; ; ++end) {
        if (*end && *end != L'\\') continue;
        WCHAR saved = *end;
        *end = 0;
        DWORD attr = GetFileAttributesW(path);
        if (attr == INVALID_FILE_ATTRIBUTES) { *end = saved; return -1; }
        if (attr & FILE_ATTRIBUTE_REPARSE_POINT) { *end = saved; return 1; }
        *end = saved;
        if (!saved) break;
        part = end + 1;
    }
    return 0;
}

static int remove_dir_no_reparse_rec(const WCHAR* dir, int depth) {
    if (depth > 24) return 0;
    DWORD attr = GetFileAttributesW(dir);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT) || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    WCHAR pat[1080];
    size_t L = wcslen(dir);
    if (L + 4 >= 1079) return 0;
    _snwprintf(pat, 1079, (L > 0 && dir[L - 1] == L'\\') ? L"%ls*" : L"%ls\\*", dir);
    pat[1079] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    int ok = 1;
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) continue;
            WCHAR sub[1080];
            if (L + wcslen(fd.cFileName) + 2 >= 1079) { ok = 0; continue; }
            _snwprintf(sub, 1079, (L > 0 && dir[L - 1] == L'\\') ? L"%ls%ls" : L"%ls\\%ls", dir, fd.cFileName);
            sub[1079] = 0;
            if (!wb_extend(sub, 1080)) { ok = 0; continue; }
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { ok = 0; continue; }
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!remove_dir_no_reparse_rec(sub, depth + 1)) ok = 0;
            } else {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(sub, fd.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
                if (!DeleteFileW(sub)) ok = 0;
            }
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    if (attr & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(dir, attr & ~FILE_ATTRIBUTE_READONLY);
    return ok && RemoveDirectoryW(dir);
}

int32_t wb_disk_remove_cache_dir(const uint8_t* path_u8, size_t plen) {
    if (wb_disk_is_reparse(path_u8, plen) != 0) return 0;
    char p[4096];
    if (!path_u8 || plen < 4 || plen >= sizeof(p)) return 0;
    memcpy(p, path_u8, plen); p[plen] = '\0';
    WCHAR wp[1024];
    if (utf8_to_wide_ext(p, wp, 1024) <= 0) return 0;
    return remove_dir_no_reparse_rec(wp, 0) ? 1 : 0;
}

static int is_artifact_dir_w(const WCHAR* name) {
    return _wcsicmp(name, L"target") == 0 ||
           _wcsicmp(name, L"build") == 0 ||
           _wcsicmp(name, L"dist") == 0 ||
           _wcsicmp(name, L".next") == 0 ||
           _wcsicmp(name, L".nuxt") == 0 ||
           _wcsicmp(name, L"obj") == 0 ||
           _wcsicmp(name, L"cmake-build-debug") == 0 ||
           _wcsicmp(name, L"cmake-build-release") == 0 ||
           _wcsicmp(name, L"__pycache__") == 0 ||
           _wcsicmp(name, L".pytest_cache") == 0 ||
           _wcsicmp(name, L".mypy_cache") == 0 ||
           _wcsicmp(name, L".turbo") == 0;
}

static int is_cache_dir_w(const WCHAR* name) {
    return _wcsicmp(name, L"node_modules") == 0 ||
           _wcsicmp(name, L".venv") == 0 ||
           _wcsicmp(name, L"venv") == 0 ||
           _wcsicmp(name, L"npm-cache") == 0 ||
           _wcsicmp(name, L"pip-cache") == 0 ||
           _wcsicmp(name, L"v3-cache") == 0 ||
           _wcsicmp(name, L".gradle") == 0;
}

static void strip_tabs_newlines(char* s) {
    for (; *s; ++s) if (*s == '\t' || *s == '\r' || *s == '\n') *s = ' ';
}

// Mutation keeps each ancestor open without write/delete sharing until both
// the verified destination and ledger have been published.
typedef struct {
    HANDLE dirs[3 * MAX_PATH];
    size_t count;
    HANDLE source, target, lock;
    int published;
    WCHAR dst[MAX_PATH];
} DiskMove;
enum PathUse { CHECK_PATH, PIN_SOURCE, PIN_TARGET, PIN_LEDGER };

// Existing sources must resolve to the exact long DOS path supplied by
// the caller. Never follow a junction to establish an ancestor's identity.
static int cleanup_path(const uint8_t *src, size_t len, int directory, int output, WCHAR *path, DiskMove *m, enum PathUse use) {
    if (!src || len < 4 || len >= 4 * MAX_PATH || memchr(src, 0, len)) return 0;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)src,
                                (int)len, path, MAX_PATH - 2);
    if (n < 4 || !((path[0] >= 'A' && path[0] <= 'Z') ||
                   (path[0] >= 'a' && path[0] <= 'z')) || path[1] != ':') return 0;
    for (int i = 0; i < n; ++i) if (path[i] == '/') path[i] = '\\';
    path[n] = path[n+1] = 0;
    if (path[2] != '\\' || wcspbrk(path + 3, L":*?\"<>|~")) return 0;
    WCHAR drive[] = L"C:\\";
    drive[0] = path[0];
    if (GetDriveTypeW(drive) != DRIVE_FIXED) return 0;
    // Permit the default ledger and payload store beneath the profile only.
    WCHAR local[MAX_PATH];
    DWORD count = output ? GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) : 0;
    int profile_store = count && count < MAX_PATH && count < (DWORD)n &&
        CompareStringOrdinal(path, count, local, count, TRUE) == CSTR_EQUAL &&
        !_wcsnicmp(path + count, L"\\WinBlood\\quarantine\\", 21);
    WCHAR *part = path + 3;
    for (WCHAR *end = part; ; end++) {
        if (*end && *end != '\\') {
            if (*end < 32) return 0;
            continue;
        }
        if (end == part || end[-1] == '.' || end[-1] == ' ') return 0;
        int last = !*end;
        *end = 0;
        if (is_system_skip_dir(part) && !(profile_store && part == path + 3 && !_wcsicmp(part, L"Users"))) return 0;
        DWORD access = last && use == PIN_SOURCE ? GENERIC_READ | DELETE : FILE_READ_ATTRIBUTES;
        DWORD share = m ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_WRITE;
        HANDLE h = CreateFileW(path, access, share,
            NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            DWORD err = GetLastError();
            if (use == PIN_SOURCE || (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND)) return 0;
            if (last && use == PIN_TARGET) return 1;
            if (!output) return 0;
            if (last) return 1;
            if (m) {
                if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return 0;
                h = CreateFileW(path, access, share, NULL, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
                if (h == INVALID_HANDLE_VALUE) return 0;
            } else {
                *end = '\\';
                part = end + 1;
                continue;
            }
        }
        WCHAR resolved[MAX_PATH + 8];
        BY_HANDLE_FILE_INFORMATION info;
        DWORD size = GetFinalPathNameByHandleW(h, resolved, MAX_PATH + 8, FILE_NAME_NORMALIZED);
        int ok = size > 4 && size < MAX_PATH + 8 && !wcsncmp(resolved, L"\\\\?\\", 4) &&
            CompareStringOrdinal(resolved + 4, -1, path, -1, TRUE) == CSTR_EQUAL &&
            GetFileInformationByHandle(h, &info) && GetFileType(h) == FILE_TYPE_DISK &&
            !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            !!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == (!last || directory);
        if (ok && m && !last) m->dirs[m->count++] = h;
        else if (ok && last && use == PIN_SOURCE && info.nNumberOfLinks == 1) m->source = h;
        else {
            CloseHandle(h);
            if (use == PIN_SOURCE || use == PIN_TARGET) return 0;
        }
        if (!ok || last) return ok;
        *end = '\\';
        part = end + 1;
    }
}

int32_t wb_disk_safe_source(const uint8_t *src, size_t len, uint8_t directory) {
    WCHAR path[MAX_PATH];
    return cleanup_path(src, len, directory != 0, 0, path, NULL, CHECK_PATH);
}

int32_t wb_disk_safe_output(const uint8_t *src, size_t len) {
    WCHAR path[MAX_PATH];
    return cleanup_path(src, len, 0, 1, path, NULL, CHECK_PATH);
}

static void walk_cleanup_rec(
    const WCHAR* dir_w,
    const char* dir_u8,
    const char* parent_name,
    uint64_t now_u, uint64_t stale_days,
    int depth,
    char* dst,
    size_t cap,
    size_t* pos,
    int* emitted
) {
    if (depth > 5 || *emitted >= 512 || *pos + 512 >= cap) return;
    WCHAR pat[1080];
    size_t L = wcslen(dir_w);
    if (L > 0 && dir_w[L - 1] == L'\\') _snwprintf(pat, 1079, L"%ls*", dir_w);
    else _snwprintf(pat, 1079, L"%ls\\*", dir_w);
    pat[1079] = L'\0';

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (hf == INVALID_HANDLE_VALUE) return;

    do {
        if (*emitted >= 512 || *pos + 512 >= cap) break;
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')))
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (is_system_skip_dir(fd.cFileName)) continue;
        if (_wcsicmp(fd.cFileName, L".git") == 0) continue;

        WCHAR sub_w[1080];
        if (L + wcslen(fd.cFileName) + 2 >= 1079) continue;
        if (L > 0 && dir_w[L - 1] == L'\\') _snwprintf(sub_w, 1079, L"%ls%ls", dir_w, fd.cFileName);
        else _snwprintf(sub_w, 1079, L"%ls\\%ls", dir_w, fd.cFileName);
        sub_w[1079] = L'\0';
        if (!wb_extend(sub_w, 1080)) continue;

        char nm[260] = "", sub_u8[4096] = "";
        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, nm, sizeof(nm) - 1, NULL, NULL) <= 0) continue;
        snprintf(sub_u8, sizeof(sub_u8), "%s%s%s", dir_u8, (dir_u8[strlen(dir_u8) - 1] == '\\') ? "" : "\\", nm);

        uint64_t mtime = filetime_to_unix(&fd.ftLastWriteTime);
        uint64_t age_days = (now_u > mtime) ? ((now_u - mtime) / 86400ULL) : 0ULL;

        // Check if this directory is an old git worktree (contains a `.git` FILE with `gitdir: .../worktrees/...`)
        WCHAR git_f[1100];
        _snwprintf(git_f, 1099, L"%ls\\.git", sub_w);
        git_f[1099] = L'\0';
        DWORD ga = GetFileAttributesW(git_f);
        if (age_days >= stale_days && ga != INVALID_FILE_ATTRIBUTES && !(ga & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
            HANDLE gh = CreateFileW(git_f, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (gh != INVALID_HANDLE_VALUE) {
                char gbuf[384]; DWORD gr = 0;
                if (ReadFile(gh, gbuf, sizeof(gbuf) - 1, &gr, NULL) && gr > 8) {
                    gbuf[gr] = '\0';
                    strip_tabs_newlines(gbuf);
                    if (strstr(gbuf, "worktrees") != NULL) {
                        uint64_t b = 0, fc = 0;
                        sum_subtree(sub_w, &b, &fc, 0);
                        int n = snprintf(dst + *pos, cap - *pos, "worktree\t%s\t%s\t%llu\t%llu\t%llu\t%s\n",
                            sub_u8, nm, (unsigned long long)b, (unsigned long long)fc, (unsigned long long)age_days, gbuf);
                        if (n > 0 && *pos + (size_t)n < cap) { *pos += (size_t)n; (*emitted)++; }
                    }
                }
                CloseHandle(gh);
            }
        }

        if (is_artifact_dir_w(fd.cFileName) || is_cache_dir_w(fd.cFileName)) {
            if (age_days < stale_days) continue;
            uint64_t b = 0, fc = 0;
            sum_subtree(sub_w, &b, &fc, 0);
            if (b > 0) {
                const char* kind = is_artifact_dir_w(fd.cFileName) ? "artifact" : "cache";
                const char* owner = (parent_name && parent_name[0]) ? parent_name : nm;
                int n = snprintf(dst + *pos, cap - *pos, "%s\t%s\t%s\t%llu\t%llu\t%llu\t%s\n",
                    kind, sub_u8, owner, (unsigned long long)b, (unsigned long long)fc, (unsigned long long)age_days, nm);
                if (n > 0 && *pos + (size_t)n < cap) { *pos += (size_t)n; (*emitted)++; }
            }
            // Don't recurse inside giant artifact/cache trees (node_modules, target, etc.)
            continue;
        }

        walk_cleanup_rec(sub_w, sub_u8, nm, now_u, stale_days, depth + 1, dst, cap, pos, emitted);
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

int32_t wb_disk_scan_cleanup_tsv(const uint8_t* root_u8, size_t rlen, uint64_t stale_days, uint8_t* out_buf, size_t out_cap) {
    if (stale_days > 36500 || !wb_disk_safe_source(root_u8, rlen, 1)) return 0;
    if (!root_u8 || rlen == 0 || !out_buf || out_cap < 128) return 0;
    char root[4096];
    if (rlen >= sizeof(root)) return 0;
    memcpy(root, root_u8, rlen); root[rlen] = '\0';
    WCHAR wroot[1024];
    if (utf8_to_wide_ext(root, wroot, 1024) <= 0) return 0;
    const char* base = strrchr(root, '\\');
    const char* owner = (base && base[1]) ? (base + 1) : root;
    size_t pos = 0; int emitted = 0;
    walk_cleanup_rec(wroot, root, owner, now_unix_sec(), stale_days, 0, (char*)out_buf, out_cap, &pos, &emitted);
    out_buf[pos] = '\0';
    return (int32_t)pos;
}

void wb_disk_move_close(uint64_t token) {
    DiskMove *m = (DiskMove *)(uintptr_t)token;
    if (!m) return;
    if (m->target) CloseHandle(m->target);
    if (m->source) CloseHandle(m->source);
    if (m->lock) CloseHandle(m->lock);
    while (m->count) CloseHandle(m->dirs[--m->count]);
    free(m);
}

uint64_t wb_disk_move_begin(const uint8_t *src, size_t slen,
                            const uint8_t *dst, size_t dlen,
                            const uint8_t *ledger, size_t llen, uint8_t restore) {
    DiskMove *m = calloc(1, sizeof(*m));
    if (!m) return 0;
    WCHAR path[MAX_PATH];
    if (!cleanup_path(src, slen, 0, restore, path, m, PIN_SOURCE) ||
        !cleanup_path(ledger, llen, 0, 1, path, m, PIN_LEDGER)) goto fail;
    // CREATE_NEW never takes ownership of a pre-existing lock or reparse point.
    if (wcslen(path) + 5 >= MAX_PATH) goto fail;
    wcscat(path, L".lock");
    HANDLE lock = CreateFileW(path, DELETE, 0, NULL, CREATE_NEW,
                              FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (lock == INVALID_HANDLE_VALUE) goto fail;
    m->lock = lock;
    if (!cleanup_path(dst, dlen, 0, !restore, m->dst, m, PIN_TARGET)) goto fail;
    return (uint64_t)(uintptr_t)m;
fail:
    wb_disk_move_close((uint64_t)(uintptr_t)m);
    return 0;
}

static int discard_handle(HANDLE h) {
    FILE_DISPOSITION_INFO info = { TRUE };
    return SetFileInformationByHandle(h, FileDispositionInfo, &info, sizeof(info));
}

static int same_bytes(HANDLE h, const uint8_t *data, size_t len) {
    LARGE_INTEGER size, zero = {0};
    if (!GetFileSizeEx(h, &size) || size.QuadPart != (LONGLONG)len ||
        !SetFilePointerEx(h, zero, NULL, FILE_BEGIN)) return 0;
    BYTE buf[65536];
    while (len) {
        DWORD n = (DWORD)(len > sizeof(buf) ? sizeof(buf) : len), got = 0;
        if (!ReadFile(h, buf, n, &got, NULL) || got != n || memcmp(buf, data, n)) return 0;
        len -= n;
        data += n;
    }
    return 1;
}

int32_t wb_disk_move_publish(uint64_t token, const uint8_t *data, size_t len) {
    DiskMove *m = (DiskMove *)(uintptr_t)token;
    if (!m || m->target || !same_bytes(m->source, data, len)) return 0;
    WCHAR staging[MAX_PATH];
    wcscpy(staging, m->dst);
    WCHAR *name = wcsrchr(staging, '\\') + 1;
    if (name - staging + 26 >= MAX_PATH) return 0;
    swprintf(name, 26, L".wb-%08lx-%08lx", GetCurrentProcessId(), GetCurrentThreadId());
    HANDLE h = CreateFileW(staging, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL,
                           CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    m->target = h;
    for (size_t pos = 0; pos < len;) {
        DWORD n = (DWORD)(len - pos > 65536 ? 65536 : len - pos), wrote;
        if (!WriteFile(h, data + pos, n, &wrote, NULL) || wrote != n) goto fail;
        pos += wrote;
    }
    if (!FlushFileBuffers(h) || !same_bytes(h, data, len)) goto fail;
    // NTFS decides whether the final name is free in the rename operation.
    // Never delete or replace a file created by another process in the interim.
    union { FILE_RENAME_INFO info; BYTE bytes[sizeof(FILE_RENAME_INFO) + MAX_PATH * sizeof(WCHAR)]; } dest = {0};
    dest.info.ReplaceIfExists = FALSE;
    dest.info.FileNameLength = (DWORD)(wcslen(m->dst) * sizeof(WCHAR));
    memcpy(dest.info.FileName, m->dst, dest.info.FileNameLength);
    if (!SetFileInformationByHandle(h, FileRenameInfo, &dest.info, sizeof(dest))) goto fail;
    m->published = 1;
    return 1;
fail:
    discard_handle(h);
    return 0;
}

int32_t wb_disk_move_finish(uint64_t token) {
    DiskMove *m = (DiskMove *)(uintptr_t)token;
    return m && m->published && discard_handle(m->source);
}

// ============================================================================
// Interactive Treemap + Integrated Disk Cleanup + App Storage UI
// ============================================================================

typedef struct {
    char name[780], path[4878];
    uint64_t bytes, files;
    int is_dir;
    RECT rc;
} TmTile;

typedef struct {
    char id[64], category[32], data_class[24], regen_cost[24];
    char path[1024], owner[160], action[32], reason[320];
    uint64_t bytes, age_days;
    int undo, selected;
} CleanRow;

typedef struct {
    char id[64], path[1024], repo[128], branch[160];
    char git_state[32], lease_state[24], lease_agent[64];
    char eligibility[40], action[32], reason[320];
    uint64_t size_bytes, cache_bytes, inactive_hours;
} WorktreeRow;

static RECT cleaner, parent_button, ranking[10];
static RECT tab_treemap_rc, tab_cleanup_rc, tab_wt_rc, tab_app_rc, apps_btn_rc;
static RECT clean_scan_rc, clean_games_rc, clean_review_rc;
static RECT clean_filter_rc[6];
static RECT wt_scan_rc, wt_review_rc;
static RECT wt_filter_rc[6];
static int g_active_tab = 0; // 0=Treemap, 1=Disk Cleanup, 2=App Storage, 3=Worktrees
static int g_clean_filter = 0; // 0=All, 1=Regenerable, 2=Unique/Dups, 3=Build/Caches, 4=Worktrees, 5=Games
static int g_clean_scroll = 0, g_clean_sel = 0, g_include_games = 0;
static CleanRow g_clean_rows[512];
static int g_clean_cnt = 0;
static CleanRow g_app_rows[64];
static int g_app_cnt = 0;
static char g_app_title[160] = "";
static WorktreeRow g_wt_rows[512];
static int g_wt_cnt = 0, g_wt_filter = 0, g_wt_scroll = 0, g_wt_sel = 0;

static int ranking_start;
static HWND disk_window;
static int selected_tile, request_clean;
static TmTile g_tiles[128];
static int g_tile_cnt, child_count, smallest;
static char   g_cur_root[4096] = "C:\\";
static uint64_t g_tot_bytes = 0, g_scan_ms = 0;
static HFONT  g_df_b = NULL, g_df_s = NULL;

#define WM_APP_DISK_SCAN_DONE (WM_APP + 41)
#define TIMER_DISK_POLL       61
typedef struct {
    char root[4096];
    HWND notify;
    int generation;
    HANDLE thread;
    volatile LONG cancel;
    volatile LONG64 folders_seen, files_seen, bytes_seen;
    TmTile tiles[128];
    int tile_cnt, child_count, smallest;
    uint64_t total_bytes, scan_ms;
    int cancelled, failed;
} DiskScanJob;
static DiskScanJob* g_disk_job = NULL;
static int g_disk_generation = 0;
static UINT_PTR g_disk_timer = 0;
static int g_scanning = 0, g_cancel_requested = 0;
static WCHAR g_scan_note[160] = L"";

static int cmp_tile(const void* a, const void* b) {
    const TmTile* x = (const TmTile*)a; const TmTile* y = (const TmTile*)b;
    return (x->bytes > y->bytes) ? -1 : (x->bytes < y->bytes ? 1 : 0);
}

// Count the whole folder, retaining only the largest entries for the ranked view.
static void record_child(const char *name,const char *path,uint64_t bytes,uint64_t files,int is_dir) {
    child_count++;
    g_tot_bytes+=bytes;
    if(!bytes) return;
    int idx=g_tile_cnt;
    if(idx==128) {
        if(bytes<=g_tiles[smallest].bytes) return;
        idx=smallest;
    } else g_tile_cnt++;
    TmTile *t=&g_tiles[idx];
    strcpy_s(t->name,sizeof(t->name),name);
    strcpy_s(t->path,sizeof(t->path),path);
    t->bytes=bytes;
    t->files=files;
    t->is_dir=is_dir;
    if(idx==smallest) {
        for(int i=0;i<g_tile_cnt;i++) if(g_tiles[i].bytes<g_tiles[smallest].bytes) smallest=i;
    } else if(bytes<g_tiles[smallest].bytes) smallest=idx;
}

static void job_record_child(DiskScanJob* j, const char* name, const char* path, uint64_t bytes, uint64_t files, int is_dir) {
    j->child_count++;
    j->total_bytes += bytes;
    if(!bytes) return;
    int idx=j->tile_cnt;
    if(idx==128) {
        if(bytes<=j->tiles[j->smallest].bytes) return;
        idx=j->smallest;
    } else j->tile_cnt++;
    TmTile *t=&j->tiles[idx];
    strcpy_s(t->name,sizeof(t->name),name);
    strcpy_s(t->path,sizeof(t->path),path);
    t->bytes=bytes; t->files=files; t->is_dir=is_dir; SetRectEmpty(&t->rc);
    if(idx==j->smallest) {
        for(int i=0;i<j->tile_cnt;i++) if(j->tiles[i].bytes<j->tiles[j->smallest].bytes) j->smallest=i;
    } else if(bytes<j->tiles[j->smallest].bytes) j->smallest=idx;
}

static int job_cancelled(const DiskScanJob* j) { return InterlockedCompareExchange((volatile LONG*)&j->cancel,0,0)!=0; }

// Worker-only recursion. It never touches UI globals: results live in the job
// until the UI thread receives WM_APP_DISK_SCAN_DONE. Cancellation is polled
// for every directory entry so leaving a slow tree is prompt.
static int job_sum_subtree(DiskScanJob* j, const WCHAR* dir, uint64_t* out_bytes, uint64_t* out_files, int depth) {
    if(depth>16) return 1;
    if(job_cancelled(j)) return 0;
    WCHAR pat[1080];
    size_t L=wcslen(dir);
    if(L>0&&dir[L-1]==L'\\') _snwprintf(pat,1079,L"%ls*",dir);
    else _snwprintf(pat,1079,L"%ls\\*",dir);
    pat[1079]=L'\0';
    WIN32_FIND_DATAW fd;
    HANDLE hf=FindFirstFileExW(pat,FindExInfoBasic,&fd,FindExSearchNameMatch,NULL,FIND_FIRST_EX_LARGE_FETCH);
    if(hf==INVALID_HANDLE_VALUE) return 1;
    int keep=1;
    do {
        if(job_cancelled(j)){ keep=0; break; }
        if(fd.cFileName[0]==L'.'&&(fd.cFileName[1]==L'\0'||(fd.cFileName[1]==L'.'&&fd.cFileName[2]==L'\0'))) continue;
        if(fd.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if(fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) {
            WCHAR sub[1080];
            if(L+wcslen(fd.cFileName)+2>=1079) continue;
            if(L>0&&dir[L-1]==L'\\') _snwprintf(sub,1079,L"%ls%ls",dir,fd.cFileName);
            else _snwprintf(sub,1079,L"%ls\\%ls",dir,fd.cFileName);
            sub[1079]=L'\0';
            if(wb_extend(sub,1080)) {
                InterlockedIncrement64(&j->folders_seen);
                if(!job_sum_subtree(j,sub,out_bytes,out_files,depth+1)){ keep=0; break; }
            }
        } else {
            uint64_t bytes=((uint64_t)fd.nFileSizeHigh<<32)|fd.nFileSizeLow;
            *out_bytes+=bytes; (*out_files)++;
            InterlockedIncrement64(&j->files_seen);
            InterlockedExchangeAdd64(&j->bytes_seen,(LONG64)bytes);
        }
    } while(FindNextFileW(hf,&fd));
    FindClose(hf);
    return keep;
}

static void disk_scan_job_run(DiskScanJob* j) {
    ULONGLONG t0=GetTickCount64();
    WCHAR wroot[1024], wpat[1060];
    if(utf8_to_wide_ext(j->root,wroot,1024)<=0){ j->failed=1; goto done; }
    size_t L=wcslen(wroot);
    if(L>0&&wroot[L-1]==L'\\') _snwprintf(wpat,1059,L"%ls*",wroot);
    else _snwprintf(wpat,1059,L"%ls\\*",wroot);
    wpat[1059]=L'\0';
    WIN32_FIND_DATAW fd;
    HANDLE hf=FindFirstFileExW(wpat,FindExInfoBasic,&fd,FindExSearchNameMatch,NULL,FIND_FIRST_EX_LARGE_FETCH);
    if(hf==INVALID_HANDLE_VALUE) {
        if(GetLastError()!=ERROR_FILE_NOT_FOUND) j->failed=1;
        goto done;
    }
    do {
        if(job_cancelled(j)){ j->cancelled=1; break; }
        if(fd.cFileName[0]==L'.'&&(fd.cFileName[1]==L'\0'||(fd.cFileName[1]==L'.'&&fd.cFileName[2]==L'\0'))) continue;
        if(fd.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char un[780], ufull[4878];
        if(WideCharToMultiByte(CP_UTF8,0,fd.cFileName,-1,un,sizeof(un)-1,NULL,NULL)<=0) continue;
        snprintf(ufull,sizeof(ufull),"%s%s%s",j->root,(j->root[strlen(j->root)-1]=='\\')?"":"\\",un);
        uint64_t bytes=0, files=0; int is_dir=(fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)?1:0;
        if(is_dir) {
            WCHAR sub[1080];
            if(L+wcslen(fd.cFileName)+2>=1079) continue;
            if(L>0&&wroot[L-1]==L'\\') _snwprintf(sub,1079,L"%ls%ls",wroot,fd.cFileName);
            else _snwprintf(sub,1079,L"%ls\\%ls",wroot,fd.cFileName);
            sub[1079]=L'\0';
            if(wb_extend(sub,1080)) {
                InterlockedIncrement64(&j->folders_seen);
                if(!job_sum_subtree(j,sub,&bytes,&files,1)){ if(job_cancelled(j)) j->cancelled=1; break; }
            }
        } else {
            bytes=((uint64_t)fd.nFileSizeHigh<<32)|fd.nFileSizeLow; files=1;
            InterlockedIncrement64(&j->files_seen);
            InterlockedExchangeAdd64(&j->bytes_seen,(LONG64)bytes);
        }
        job_record_child(j,un,ufull,bytes,files,is_dir);
    } while(FindNextFileW(hf,&fd));
    FindClose(hf);
    if(j->tile_cnt>1) qsort(j->tiles,(size_t)j->tile_cnt,sizeof(TmTile),cmp_tile);
done:
    if(job_cancelled(j)) j->cancelled=1;
    j->scan_ms=GetTickCount64()-t0;
}

static DWORD WINAPI disk_scan_worker(void* arg) {
    DiskScanJob* j=(DiskScanJob*)arg;
    disk_scan_job_run(j);
    PostMessageW(j->notify,WM_APP_DISK_SCAN_DONE,(WPARAM)j->generation,(LPARAM)j);
    return 0;
}

static void disk_stop_worker(HWND hwnd) {
    if(g_disk_job) {
        InterlockedExchange(&g_disk_job->cancel,1);
        if(g_disk_job->thread) {
            WaitForSingleObject(g_disk_job->thread,INFINITE);
            CloseHandle(g_disk_job->thread);
        }
        free(g_disk_job); g_disk_job=NULL;
    }
    if(hwnd&&g_disk_timer){ KillTimer(hwnd,TIMER_DISK_POLL); g_disk_timer=0; }
    g_scanning=0; g_cancel_requested=0;
}

static void disk_begin_scan(HWND hwnd,const char* root) {
    if(strlen(root)>=sizeof(g_cur_root)) return;
    disk_stop_worker(hwnd);
    memmove(g_cur_root,root,strlen(root)+1);
    selected_tile=ranking_start=smallest=child_count=g_tile_cnt=0;
    g_tot_bytes=0; g_scan_ms=0; g_scan_note[0]=L'\0';
    DiskScanJob* j=(DiskScanJob*)calloc(1,sizeof(DiskScanJob));
    if(!j){ g_scanning=0; wcscpy(g_scan_note,L"Could not allocate the scan job."); InvalidateRect(hwnd,NULL,FALSE); return; }
    snprintf(j->root,sizeof(j->root),"%s",root);
    j->notify=hwnd; j->generation=++g_disk_generation;
    g_disk_job=j; g_scanning=1; g_cancel_requested=0;
    j->thread=CreateThread(NULL,0,disk_scan_worker,j,0,NULL);
    if(!j->thread) {
        g_disk_job=NULL; g_scanning=0; free(j);
        wcscpy(g_scan_note,L"Could not start the background scan."); InvalidateRect(hwnd,NULL,FALSE); return;
    }
    g_disk_timer=SetTimer(hwnd,TIMER_DISK_POLL,66,NULL);
    InvalidateRect(hwnd,NULL,FALSE);
}

static void disk_cancel_scan(HWND hwnd) {
    if(!g_scanning||!g_disk_job) return;
    g_cancel_requested=1;
    InterlockedExchange(&g_disk_job->cancel,1);
    InvalidateRect(hwnd,NULL,FALSE);
}

static void disk_finish_job(HWND hwnd,DiskScanJob* j) {
    if(j->thread){ WaitForSingleObject(j->thread,0); CloseHandle(j->thread); j->thread=NULL; }
    if(j->cancelled) {
        g_scanning=0; g_cancel_requested=0;
        wcscpy(g_scan_note,L"Scan cancelled. Press F5 to scan again.");
    } else if(j->failed) {
        g_scanning=0; g_cancel_requested=0;
        wcscpy(g_scan_note,L"This folder could not be scanned.");
    } else {
        g_tile_cnt=j->tile_cnt; child_count=j->child_count; smallest=j->smallest; g_tot_bytes=j->total_bytes; g_scan_ms=j->scan_ms;
        if(g_tile_cnt>0) memcpy(g_tiles,j->tiles,(size_t)g_tile_cnt*sizeof(TmTile));
        g_scanning=0; g_cancel_requested=0; selected_tile=ranking_start=0; g_scan_note[0]=L'\0';
    }
    if(g_disk_timer){ KillTimer(hwnd,TIMER_DISK_POLL); g_disk_timer=0; }
    InvalidateRect(hwnd,NULL,FALSE);
}

static void fmt_gb(uint64_t b, char* out, size_t cap) {
    if (b >= 1073741824ULL) snprintf(out, cap, "%.2f GB", (double)b / 1073741824.0);
    else if (b >= 1048576ULL) snprintf(out, cap, "%.1f MB", (double)b / 1048576.0);
    else if(b>=1024) snprintf(out,cap,"%.1f KB",(double)b/1024);
    else snprintf(out,cap,"%llu B",(unsigned long long)b);
}

static int parse_clean_tsv_into(const uint8_t* tsv_u8, size_t tlen, CleanRow* out, int max_n) {
    if (!tsv_u8 || tlen == 0) return 0;
    char* copy = (char*)malloc(tlen + 1);
    if (!copy) return 0;
    memcpy(copy, tsv_u8, tlen); copy[tlen] = '\0';
    int cnt = 0;
    char* p = copy;
    while (*p && cnt < max_n) {
        char* nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        if (*p) {
            char* cols[12] = {0};
            int ci = 0;
            char* c = p;
            while (ci < 12) {
                cols[ci++] = c;
                char* tab = strchr(c, '\t');
                if (!tab) break;
                *tab = '\0';
                c = tab + 1;
            }
            if (ci >= 11) {
                CleanRow* r = &out[cnt++];
                memset(r, 0, sizeof(*r));
                snprintf(r->id, sizeof(r->id), "%s", cols[0]);
                snprintf(r->category, sizeof(r->category), "%s", cols[1]);
                snprintf(r->data_class, sizeof(r->data_class), "%s", cols[2]);
                snprintf(r->regen_cost, sizeof(r->regen_cost), "%s", cols[3]);
                snprintf(r->path, sizeof(r->path), "%s", cols[4]);
                snprintf(r->owner, sizeof(r->owner), "%s", cols[5]);
                r->bytes = _strtoui64(cols[6], NULL, 10);
                r->age_days = _strtoui64(cols[7], NULL, 10);
                snprintf(r->action, sizeof(r->action), "%s", cols[8]);
                r->undo = atoi(cols[9]);
                r->selected = atoi(cols[10]);
                if (ci >= 12) snprintf(r->reason, sizeof(r->reason), "%s", cols[11]);
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(copy);
    return cnt;
}

int32_t wb_disk_set_cleanup_tsv(const uint8_t* tsv_u8, size_t tlen, uint8_t include_games) {
    g_clean_cnt = parse_clean_tsv_into(tsv_u8, tlen, g_clean_rows, 512);
    g_include_games = include_games ? 1 : 0;
    g_clean_scroll = 0; g_clean_sel = 0;
    g_active_tab = 1;
    if (disk_window) InvalidateRect(disk_window, NULL, FALSE);
    return g_clean_cnt;
}

int32_t wb_disk_set_app_storage_tsv(const uint8_t* app_u8, size_t alen, const uint8_t* tsv_u8, size_t tlen) {
    size_t n = alen < sizeof(g_app_title) - 1 ? alen : sizeof(g_app_title) - 1;
    if (app_u8 && n > 0) { memcpy(g_app_title, app_u8, n); g_app_title[n] = '\0'; }
    g_app_cnt = parse_clean_tsv_into(tsv_u8, tlen, g_app_rows, 64);
    if (disk_window) InvalidateRect(disk_window, NULL, FALSE);
    return g_app_cnt;
}

int32_t wb_disk_set_worktrees_tsv(const uint8_t* tsv_u8, size_t tlen) {
    g_wt_cnt = 0;
    if (tsv_u8 && tlen > 0) {
        char* copy = (char*)malloc(tlen + 1);
        if (copy) {
            memcpy(copy, tsv_u8, tlen);
            copy[tlen] = '\0';
            char* p = copy;
            while (*p && g_wt_cnt < 512) {
                char* nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                if (*p) {
                    char* cols[13] = {0};
                    int ci = 0;
                    char* c = p;
                    while (ci < 13) {
                        cols[ci++] = c;
                        char* tab = strchr(c, '\t');
                        if (!tab) break;
                        *tab = '\0';
                        c = tab + 1;
                    }
                    if (ci >= 12) {
                        WorktreeRow* r = &g_wt_rows[g_wt_cnt++];
                        memset(r, 0, sizeof(*r));
                        snprintf(r->id, sizeof(r->id), "%s", cols[0]);
                        snprintf(r->path, sizeof(r->path), "%s", cols[1]);
                        snprintf(r->repo, sizeof(r->repo), "%s", cols[2]);
                        snprintf(r->branch, sizeof(r->branch), "%s", cols[3]);
                        snprintf(r->git_state, sizeof(r->git_state), "%s", cols[4]);
                        snprintf(r->lease_state, sizeof(r->lease_state), "%s", cols[5]);
                        snprintf(r->lease_agent, sizeof(r->lease_agent), "%s", cols[6]);
                        snprintf(r->eligibility, sizeof(r->eligibility), "%s", cols[7]);
                        snprintf(r->action, sizeof(r->action), "%s", cols[8]);
                        r->size_bytes = _strtoui64(cols[9], NULL, 10);
                        r->cache_bytes = _strtoui64(cols[10], NULL, 10);
                        r->inactive_hours = _strtoui64(cols[11], NULL, 10);
                        if (ci >= 13) snprintf(r->reason, sizeof(r->reason), "%s", cols[12]);
                    }
                }
                if (!nl) break;
                p = nl + 1;
            }
            free(copy);
        }
    }
    g_wt_scroll = 0;
    g_wt_sel = 0;
    g_active_tab = 3;
    if (disk_window) InvalidateRect(disk_window, NULL, FALSE);
    return g_wt_cnt;
}

int32_t wb_disk_current_root(uint8_t* out_buf, size_t out_cap) {
    if (!out_buf || out_cap < 4) return 0;
    size_t n = strlen(g_cur_root);
    if (n >= out_cap) n = out_cap - 1;
    memcpy(out_buf, g_cur_root, n); out_buf[n] = '\0';
    return (int32_t)n;
}

static void launch_installed_apps(HWND owner) {
    WCHAR file[MAX_PATH] = {0};
    if (GetModuleFileNameW(NULL, file, MAX_PATH) >= MAX_PATH) return;
    WCHAR* name = wcsrchr(file, L'\\');
    if (!name || wcscpy_s(name + 1, MAX_PATH - (name + 1 - file), L"wb-setup.exe")) return;
    if ((INT_PTR)ShellExecuteW(owner, L"open", file, L"--apps", NULL, SW_SHOWNORMAL) <= 32) {
        MessageBoxW(owner, L"Keep wb-setup.exe beside wb-disk.exe to open Installed Apps.", L"Installed Apps", MB_OK | MB_ICONWARNING);
    }
}

static int clean_row_matches_filter(const CleanRow* r, int filter) {
    if (filter == 0) return 1;
    if (filter == 1) return strcmp(r->data_class, "regenerable") == 0;
    if (filter == 2) return strcmp(r->data_class, "unique") == 0 || strcmp(r->category, "duplicates") == 0;
    if (filter == 3) return strcmp(r->category, "build_artifacts") == 0 || strcmp(r->category, "dependency_caches") == 0 || strcmp(r->category, "temp") == 0;
    if (filter == 4) return strcmp(r->category, "old_worktrees") == 0;
    if (filter == 5) return strcmp(r->category, "game_hibernation") == 0;
    return 1;
}

static void show_review_plan_dialog(HWND hwnd) {
    uint64_t sel_regen = 0, sel_unique = 0;
    int sel_cnt = 0, undo_cnt = 0;
    for (int i = 0; i < g_clean_cnt; ++i) {
        if (!g_clean_rows[i].selected) continue;
        sel_cnt++;
        if (strcmp(g_clean_rows[i].data_class, "regenerable") == 0) sel_regen += g_clean_rows[i].bytes;
        else sel_unique += g_clean_rows[i].bytes;
        if (g_clean_rows[i].undo) undo_cnt++;
    }
    char r1[32], r2[32], rt[32];
    fmt_gb(sel_regen, r1, sizeof(r1));
    fmt_gb(sel_unique, r2, sizeof(r2));
    fmt_gb(sel_regen + sel_unique, rt, sizeof(rt));
    WCHAR msg[640];
    swprintf(msg, 640,
        L"Safe Dry-Run Cleanup Plan Summary\n\n"
        L"Selected items: %d  (Undo/Recycle supported: %d)\n"
        L"Total estimated reclaim: %hs\n"
        L"  • Regenerable (temp/build/caches): %hs\n"
        L"  • Unique / Review (duplicates/worktrees): %hs\n\n"
        L"Dry-run review only — no real user files, caches, or worktrees were modified.\n"
        L"Use CLI 'wb-disk space-scan' and 'plan-apply --dry-run' to export and test on isolated copies.",
        sel_cnt, undo_cnt, rt, r1, r2);
    MessageBoxW(hwnd, msg, L"Disk Cleanup — Safe Plan Review", MB_OK | MB_ICONINFORMATION);
}

static void draw_pill(HDC mem, RECT r, const WCHAR* label, int active, COLORREF text_col) {
    SetDCBrushColor(mem, active ? wb.selection : wb.panel);
    FillRect(mem, &r, GetStockObject(DC_BRUSH));
    SetDCBrushColor(mem, active ? wb.accent : wb.border_control);
    FrameRect(mem, &r, GetStockObject(DC_BRUSH));
    SelectObject(mem, g_df_s);
    SetTextColor(mem, active ? wb.accent_text : text_col);
    DrawTextW(mem, label, -1, &r, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
}

static void draw_u8(HDC mem, HFONT f, COLORREF col, RECT r, const char* s, UINT fl) {
    WCHAR w[1024] = {0};
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 1023);
    SelectObject(mem, f); SetTextColor(mem, col);
    DrawTextW(mem, w, -1, &r, fl | DT_NOPREFIX);
}

// Split near half the remaining bytes along the longest side. Each tile
// owns its painted rectangle, so hit testing follows the same partition.
static void layout_tiles(int first,int end,RECT bounds,uint64_t total) {
    if(end<=first || IsRectEmpty(&bounds)) return;
    if(end==first+1) {
        InflateRect(&bounds,-1,-1);
        if(!IsRectEmpty(&bounds)) g_tiles[first].rc=bounds;
        return;
    }
    int mid=first+1;
    uint64_t part=g_tiles[first].bytes;
    while(mid<end-1 && part<total/2 && g_tiles[mid].bytes<total-2*part)
        part+=g_tiles[mid++].bytes;
    RECT a=bounds,b=bounds;
    double share=(double)part/total;
    int width=bounds.right-bounds.left, height=bounds.bottom-bounds.top;
    if(width>=height) a.right=b.left=bounds.left+(int)(width*share+0.5);
    else a.bottom=b.top=bounds.top+(int)(height*share+0.5);
    layout_tiles(first,mid,a,part);
    layout_tiles(mid,end,b,total-part);
}

static void paint_cleanup_view(HDC mem, int W, int H, CleanRow* rows, int count, int is_app_view) {
    uint64_t regen_b = 0, unique_b = 0, dup_b = 0, game_b = 0, sel_b = 0;
    int sel_c = 0;
    for (int i = 0; i < count; ++i) {
        if (strcmp(rows[i].data_class, "regenerable") == 0) regen_b += rows[i].bytes;
        else unique_b += rows[i].bytes;
        if (strcmp(rows[i].category, "duplicates") == 0) dup_b += rows[i].bytes;
        if (strcmp(rows[i].category, "game_hibernation") == 0) game_b += rows[i].bytes;
        if (rows[i].selected) { sel_b += rows[i].bytes; sel_c++; }
    }

    // Summary Strip
    int sy = 76;
    int cw = (W - 36 - 24) / 4;
    if (cw < 120) cw = 120;
    char s1[32], s2[32], s3[32], s4[32];
    fmt_gb(regen_b, s1, sizeof(s1));
    fmt_gb(unique_b, s2, sizeof(s2));
    fmt_gb(is_app_view ? (regen_b + unique_b) : dup_b, s3, sizeof(s3));
    fmt_gb(is_app_view ? regen_b : (sel_b ? sel_b : game_b), s4, sizeof(s4));
    const char* titles[4] = {
        is_app_view ? "App Binaries (Regenerable)" : "Regenerable Space",
        is_app_view ? "App User Data (Unique)" : "Unique / Review Space",
        is_app_view ? "Total App Footprint" : "Exact Duplicate Waste",
        is_app_view ? "Associated Folders" : (sel_c > 0 ? "Selected for Plan" : "Game Hibernation")
    };
    char vals[4][48];
    snprintf(vals[0], 48, "%s", s1);
    snprintf(vals[1], 48, "%s", s2);
    snprintf(vals[2], 48, "%s", s3);
    if (is_app_view) snprintf(vals[3], 48, "%d locations", count);
    else snprintf(vals[3], 48, "%s", s4);
    COLORREF accents[4] = { wb.ok, wb.warn, wb.accent_text, wb.text };

    for (int i = 0; i < 4; ++i) {
        RECT card = { 18 + i * (cw + 8), sy, 18 + i * (cw + 8) + cw, sy + 56 };
        SetDCBrushColor(mem, wb.surface); FillRect(mem, &card, GetStockObject(DC_BRUSH));
        SetDCBrushColor(mem, wb.border); FrameRect(mem, &card, GetStockObject(DC_BRUSH));
        draw_u8(mem, g_df_s, wb.muted, (RECT){ card.left + 10, card.top + 6, card.right - 8, card.top + 24 }, titles[i], DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_u8(mem, g_df_b, accents[i], (RECT){ card.left + 10, card.top + 26, card.right - 8, card.bottom - 4 }, vals[i], DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    // Filter + Action bar (Cleanup view only)
    int ly = sy + 66;
    if (!is_app_view) {
        const WCHAR* flbl[6] = { L"All", L"Regenerable", L"Unique/Dups", L"Build/Cache", L"Worktrees", L"Games" };
        int fx = 18;
        for (int i = 0; i < 6; ++i) {
            int fw = (i == 0) ? 54 : (i == 2 || i == 3 ? 104 : 92);
            clean_filter_rc[i] = (RECT){ fx, ly, fx + fw, ly + 28 };
            draw_pill(mem, clean_filter_rc[i], flbl[i], g_clean_filter == i, wb.text);
            fx += fw + 6;
        }
        clean_review_rc = (RECT){ W - 168, ly, W - 18, ly + 28 };
        clean_games_rc  = (RECT){ W - 318, ly, W - 176, ly + 28 };
        clean_scan_rc   = (RECT){ W - 434, ly, W - 326, ly + 28 };
        draw_pill(mem, clean_scan_rc, L"Rescan", 0, wb.accent_text);
        draw_pill(mem, clean_games_rc, g_include_games ? L"Games: On" : L"Games: Off", g_include_games, wb.text);
        draw_pill(mem, clean_review_rc, L"Review Dry-Run Plan", 1, wb.accent_text);
        ly += 38;
    } else {
        char hdr[256];
        snprintf(hdr, sizeof(hdr), "App-associated storage for %s  (click a folder to open in Treemap)", g_app_title[0] ? g_app_title : "Selected App");
        draw_u8(mem, g_df_b, wb.text, (RECT){ 18, ly, W - 18, ly + 28 }, hdr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        ly += 34;
    }

    // Table Header
    RECT th = { 18, ly, W - 18, ly + 24 };
    SetDCBrushColor(mem, wb.panel); FillRect(mem, &th, GetStockObject(DC_BRUSH));
    draw_u8(mem, g_df_s, wb.muted, (RECT){ 26, ly, W - 450, ly + 24 }, "Path / Reason", DT_SINGLELINE | DT_VCENTER);
    draw_u8(mem, g_df_s, wb.muted, (RECT){ W - 442, ly, W - 312, ly + 24 }, "Owner", DT_SINGLELINE | DT_VCENTER);
    draw_u8(mem, g_df_s, wb.muted, (RECT){ W - 306, ly, W - 210, ly + 24 }, "Class", DT_SINGLELINE | DT_VCENTER);
    draw_u8(mem, g_df_s, wb.muted, (RECT){ W - 204, ly, W - 116, ly + 24 }, "Regen Cost", DT_SINGLELINE | DT_VCENTER);
    draw_u8(mem, g_df_s, wb.muted, (RECT){ W - 112, ly, W - 26, ly + 24 }, "Size", DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    ly += 26;

    // Visible filtered rows
    int vis_idx[512]; int vis_cnt = 0;
    for (int i = 0; i < count && vis_cnt < 512; ++i) {
        if (is_app_view || clean_row_matches_filter(&rows[i], g_clean_filter)) vis_idx[vis_cnt++] = i;
    }
    int row_h = 44;
    int max_rows = (H - ly - 40) / row_h;
    if (max_rows < 1) max_rows = 1;
    if (g_clean_scroll > vis_cnt - max_rows) g_clean_scroll = vis_cnt - max_rows;
    if (g_clean_scroll < 0) g_clean_scroll = 0;

    if (vis_cnt == 0) {
        draw_u8(mem, g_df_s, wb.muted, (RECT){ 18, ly + 24, W - 18, ly + 60 },
            is_app_view ? "No associated folders found for this app." : "No cleanup candidates yet. Click 'Rescan' to estimate stale artifacts, caches, duplicates, temp, and Recycle Bin (dry-run only).",
            DT_SINGLELINE | DT_CENTER | DT_VCENTER);
    }

    for (int r = 0; r < max_rows && r + g_clean_scroll < vis_cnt; ++r) {
        int idx = vis_idx[r + g_clean_scroll];
        CleanRow* item = &rows[idx];
        int y = ly + r * row_h;
        RECT rr = { 18, y, W - 18, y + row_h - 2 };
        SetDCBrushColor(mem, (r + g_clean_scroll == g_clean_sel) ? wb.selection : ((r & 1) ? wb.surface : wb.bg));
        FillRect(mem, &rr, GetStockObject(DC_BRUSH));
        SetDCBrushColor(mem, wb.border);
        FrameRect(mem, &rr, GetStockObject(DC_BRUSH));

        int is_regen = (strcmp(item->data_class, "regenerable") == 0);
        char prefix[8];
        if (!is_app_view) snprintf(prefix, sizeof(prefix), "%s", item->selected ? "[x] " : "[ ] ");
        else prefix[0] = '\0';
        char line1[1060];
        snprintf(line1, sizeof(line1), "%s%s", prefix, item->path);
        draw_u8(mem, g_df_s, wb.text, (RECT){ 26, y + 3, W - 450, y + 22 }, line1, DT_SINGLELINE | DT_PATH_ELLIPSIS);
        draw_u8(mem, g_df_s, wb.muted, (RECT){ 26, y + 22, W - 450, y + 40 }, item->reason, DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_u8(mem, g_df_s, wb.text, (RECT){ W - 442, y + 10, W - 312, y + 34 }, item->owner, DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_u8(mem, g_df_s, is_regen ? wb.ok : wb.warn, (RECT){ W - 306, y + 10, W - 210, y + 34 },
            is_regen ? "Regenerable" : "Unique", DT_SINGLELINE);
        draw_u8(mem, g_df_s, wb.muted, (RECT){ W - 204, y + 10, W - 116, y + 34 }, item->regen_cost, DT_SINGLELINE);
        char sb[32]; fmt_gb(item->bytes, sb, sizeof(sb));
        draw_u8(mem, g_df_s, wb.text, (RECT){ W - 112, y + 10, W - 26, y + 34 }, sb, DT_SINGLELINE | DT_RIGHT);
    }

    RECT help = { 18, H - 34, W - 18, H - 6 };
    draw_u8(mem, g_df_s, wb.muted, help,
        is_app_view
            ? "Read-only app storage breakdown  ·  Double-click a folder to explore in Treemap  ·  Installed Apps opens app inventory"
            : "Dry-run estimation only (real files untouched)  ·  Click row to toggle selection  ·  Double-click to inspect in Treemap",
        DT_SINGLELINE | DT_END_ELLIPSIS);
}

static int wt_row_matches_filter(const WorktreeRow* r, int filter) {
    if (filter == 0) return 1;
    if (filter == 1) return strcmp(r->action, "git_worktree_remove") == 0;
    if (filter == 2) return strcmp(r->action, "review_only") == 0 || strcmp(r->action, "keep_protected") == 0;
    if (filter == 3) return strcmp(r->lease_state, "active") == 0;
    if (filter == 4) return strcmp(r->git_state, "dirty") == 0 || strcmp(r->git_state, "unique_commits") == 0 ||
                            strcmp(r->git_state, "detached_unreferenced") == 0 || strcmp(r->git_state, "valuable_artifacts") == 0;
    if (filter == 5) return r->cache_bytes > 0;
    return 1;
}

static void show_worktree_policy_dialog(HWND hwnd) {
    uint64_t tot_b = 0, rec_b = 0, cache_b = 0;
    int rec_cnt = 0, lease_cnt = 0, dirty_cnt = 0, unreg_cnt = 0;
    for (int i = 0; i < g_wt_cnt; ++i) {
        tot_b += g_wt_rows[i].size_bytes;
        if (strcmp(g_wt_rows[i].action, "git_worktree_remove") == 0) {
            rec_cnt++;
            rec_b += g_wt_rows[i].size_bytes;
        } else if (g_wt_rows[i].cache_bytes > 0 && strcmp(g_wt_rows[i].lease_state, "active") != 0) {
            cache_b += g_wt_rows[i].cache_bytes;
        }
        if (strcmp(g_wt_rows[i].lease_state, "active") == 0) lease_cnt++;
        if (strcmp(g_wt_rows[i].lease_state, "unregistered") == 0) unreg_cnt++;
        if (strcmp(g_wt_rows[i].git_state, "dirty") == 0 || strcmp(g_wt_rows[i].git_state, "unique_commits") == 0 ||
            strcmp(g_wt_rows[i].git_state, "detached_unreferenced") == 0 || strcmp(g_wt_rows[i].git_state, "valuable_artifacts") == 0) {
            dirty_cnt++;
        }
    }
    char st[32], sr[32], sc[32];
    fmt_gb(tot_b, st, sizeof(st));
    fmt_gb(rec_b, sr, sizeof(sr));
    fmt_gb(cache_b, sc, sizeof(sc));
    WCHAR msg[840];
    swprintf(msg, 840,
        L"Worktree Manager — Retention Policy & Dry-Run Review\n\n"
        L"Discovered linked worktrees: %d (%hs total)\n"
        L"  • Reclaimable by policy: %d (%hs)\n"
        L"  • Active agent leases (protected): %d\n"
        L"  • Dirty / Unique / Detached / Artifacts (protected): %d\n"
        L"  • Unregistered (review-only until proven inactive): %d\n"
        L"  • Reclaimable disposable caches in kept worktrees: %hs\n\n"
        L"Safety Guarantees:\n"
        L"  • Dry-run by default; UI never deletes worktrees.\n"
        L"  • Revalidates live Git status, leases, and locks immediately before cleanup.\n"
        L"  • Non-forced 'git worktree remove' only; preserves branches & writes recovery manifests.\n\n"
        L"CLI: wb-disk worktree-scan  |  wb-disk worktree-policy show  |  wb-disk worktree-clean <audit.json> --dry-run",
        g_wt_cnt, st, rec_cnt, sr, lease_cnt, dirty_cnt, unreg_cnt, sc);
    MessageBoxW(hwnd, msg, L"Worktree Manager — Policy & Dry-Run Summary", MB_OK | MB_ICONINFORMATION);
}

static void paint_worktrees_view(HDC mem, int W, int H) {
    uint64_t tot_b = 0, rec_b = 0, rev_b = 0, cache_b = 0;
    int rec_c = 0, rev_c = 0;
    for (int i = 0; i < g_wt_cnt; ++i) {
        tot_b += g_wt_rows[i].size_bytes;
        if (strcmp(g_wt_rows[i].action, "git_worktree_remove") == 0) {
            rec_b += g_wt_rows[i].size_bytes; rec_c++;
        } else {
            rev_b += g_wt_rows[i].size_bytes; rev_c++;
            if (strcmp(g_wt_rows[i].lease_state, "active") != 0) cache_b += g_wt_rows[i].cache_bytes;
        }
    }

    int sy = 76;
    int cw = (W - 36 - 24) / 4;
    if (cw < 120) cw = 120;
    char s1[32], s2[32], s3[32], s4[32];
    fmt_gb(tot_b, s1, sizeof(s1));
    fmt_gb(rec_b, s2, sizeof(s2));
    fmt_gb(rev_b, s3, sizeof(s3));
    fmt_gb(cache_b, s4, sizeof(s4));
    const char* titles[4] = {
        "Linked Worktrees",
        "Policy-Reclaimable",
        "Protected / Review-Only",
        "Disposable Caches"
    };
    char vals[4][48];
    snprintf(vals[0], 48, "%d (%s)", g_wt_cnt, s1);
    snprintf(vals[1], 48, "%d (%s)", rec_c, s2);
    snprintf(vals[2], 48, "%d (%s)", rev_c, s3);
    snprintf(vals[3], 48, "%s", s4);
    COLORREF accents[4] = { wb.text, wb.ok, wb.warn, wb.accent_text };

    for (int i = 0; i < 4; ++i) {
        RECT card = { 18 + i * (cw + 8), sy, 18 + i * (cw + 8) + cw, sy + 56 };
        SetDCBrushColor(mem, wb.surface); FillRect(mem, &card, GetStockObject(DC_BRUSH));
        SetDCBrushColor(mem, wb.border); FrameRect(mem, &card, GetStockObject(DC_BRUSH));
        draw_u8(mem, g_df_s, wb.muted, (RECT){ card.left + 10, card.top + 6, card.right - 8, card.top + 24 }, titles[i], DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_u8(mem, g_df_b, accents[i], (RECT){ card.left + 10, card.top + 26, card.right - 8, card.bottom - 4 }, vals[i], DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    int ly = sy + 66;
    const WCHAR* flbl[6] = { L"All", L"Reclaimable", L"Needs Review", L"Leased", L"Dirty/Unique", L"Caches" };
    int fx = 18;
    for (int i = 0; i < 6; ++i) {
        int fw = (i == 0) ? 48 : (i == 2 || i == 4 ? 104 : 92);
        wt_filter_rc[i] = (RECT){ fx, ly, fx + fw, ly + 28 };
        draw_pill(mem, wt_filter_rc[i], flbl[i], g_wt_filter == i, wb.text);
        fx += fw + 6;
    }
    wt_review_rc = (RECT){ W - 184, ly, W - 18, ly + 28 };
    wt_scan_rc   = (RECT){ W - 294, ly, W - 192, ly + 28 };
    draw_pill(mem, wt_scan_rc, L"Rescan", 0, wb.accent_text);
    draw_pill(mem, wt_review_rc, L"Policy & Dry-Run", 1, wb.accent_text);
    ly += 38;

    RECT th = { 18, ly, W - 18, ly + 24 };
    SetDCBrushColor(mem, wb.panel); FillRect(mem, &th, GetStockObject(DC_BRUSH));
    draw_u8(mem, g_df_s, wb.muted, (RECT){ 26, ly, W - 470, ly + 24 }, "Worktree Path / Classification Reason", DT_SINGLELINE | DT_VCENTER);
    draw_u8(mem, g_df_s, wb.muted, (RECT){ W - 462, ly, W - 322, ly + 24 }, "Repo / Branch", DT_SINGLELINE | DT_VCENTER);
    draw_u8(mem, g_df_s, wb.muted, (RECT){ W - 316, ly, W - 208, ly + 24 }, "Git State", DT_SINGLELINE | DT_VCENTER);
    draw_u8(mem, g_df_s, wb.muted, (RECT){ W - 202, ly, W - 114, ly + 24 }, "Lease", DT_SINGLELINE | DT_VCENTER);
    draw_u8(mem, g_df_s, wb.muted, (RECT){ W - 110, ly, W - 26, ly + 24 }, "Size", DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    ly += 26;

    int vis_idx[512]; int vis_cnt = 0;
    for (int i = 0; i < g_wt_cnt && vis_cnt < 512; ++i) {
        if (wt_row_matches_filter(&g_wt_rows[i], g_wt_filter)) vis_idx[vis_cnt++] = i;
    }
    int row_h = 44;
    int max_rows = (H - ly - 40) / row_h;
    if (max_rows < 1) max_rows = 1;
    if (g_wt_scroll > vis_cnt - max_rows) g_wt_scroll = vis_cnt - max_rows;
    if (g_wt_scroll < 0) g_wt_scroll = 0;

    if (vis_cnt == 0) {
        draw_u8(mem, g_df_s, wb.muted, (RECT){ 18, ly + 24, W - 18, ly + 60 },
            "No linked Git worktrees match this filter. Click 'Rescan' to discover across indexed drives (read-only).",
            DT_SINGLELINE | DT_CENTER | DT_VCENTER);
    }

    for (int r = 0; r < max_rows && r + g_wt_scroll < vis_cnt; ++r) {
        int idx = vis_idx[r + g_wt_scroll];
        WorktreeRow* item = &g_wt_rows[idx];
        int y = ly + r * row_h;
        RECT rr = { 18, y, W - 18, y + row_h - 2 };
        SetDCBrushColor(mem, (r + g_wt_scroll == g_wt_sel) ? wb.selection : ((r & 1) ? wb.surface : wb.bg));
        FillRect(mem, &rr, GetStockObject(DC_BRUSH));
        SetDCBrushColor(mem, wb.border);
        FrameRect(mem, &rr, GetStockObject(DC_BRUSH));

        int is_recl = (strcmp(item->action, "git_worktree_remove") == 0);
        char rb[300];
        snprintf(rb, sizeof(rb), "%s · %s", item->repo, item->branch);
        char ls[96];
        if (strcmp(item->lease_state, "active") == 0 && item->lease_agent[0]) snprintf(ls, sizeof(ls), "active:%s", item->lease_agent);
        else snprintf(ls, sizeof(ls), "%s", item->lease_state);
        char sb[40]; fmt_gb(item->size_bytes, sb, sizeof(sb));

        draw_u8(mem, g_df_s, wb.text, (RECT){ 26, y + 3, W - 470, y + 22 }, item->path, DT_SINGLELINE | DT_PATH_ELLIPSIS);
        draw_u8(mem, g_df_s, wb.muted, (RECT){ 26, y + 22, W - 470, y + 40 }, item->reason, DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_u8(mem, g_df_s, wb.text, (RECT){ W - 462, y + 10, W - 322, y + 34 }, rb, DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_u8(mem, g_df_s, is_recl ? wb.ok : wb.warn, (RECT){ W - 316, y + 10, W - 208, y + 34 }, item->git_state, DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_u8(mem, g_df_s, strcmp(item->lease_state, "active") == 0 ? wb.accent_text : wb.muted, (RECT){ W - 202, y + 10, W - 114, y + 34 }, ls, DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_u8(mem, g_df_s, wb.text, (RECT){ W - 110, y + 10, W - 26, y + 34 }, sb, DT_SINGLELINE | DT_RIGHT);
    }

    RECT help = { 18, H - 34, W - 18, H - 6 };
    draw_u8(mem, g_df_s, wb.muted, help,
        "Read-only Worktree Manager (branches & dirty/unique checkouts always preserved)  ·  Double-click to inspect in Treemap  ·  W to refresh",
        DT_SINGLELINE | DT_END_ELLIPSIS);
}

static int find_wt_row_at(POINT pt, int* out_vis_pos) {
    int ly = 76 + 66 + 38 + 26;
    if (pt.y < ly) return -1;
    int r = (pt.y - ly) / 44;
    int vis_idx[512]; int vis_cnt = 0;
    for (int i = 0; i < g_wt_cnt && vis_cnt < 512; ++i) {
        if (wt_row_matches_filter(&g_wt_rows[i], g_wt_filter)) vis_idx[vis_cnt++] = i;
    }
    int pos = g_wt_scroll + r;
    if (pos < 0 || pos >= vis_cnt) return -1;
    if (out_vis_pos) *out_vis_pos = pos;
    return vis_idx[pos];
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
    WCHAR path[1024]={0};
    MultiByteToWideChar(CP_UTF8,0,g_cur_root,-1,path,1024);

    // Header navigation pills on the right
    apps_btn_rc    = (RECT){ W - 134, 18, W - 18,  52 };
    cleaner        = (RECT){ W - 262, 18, W - 142, 52 };
    tab_wt_rc      = (RECT){ W - 362, 18, W - 270, 52 };
    tab_cleanup_rc = (RECT){ W - 474, 18, W - 370, 52 };
    tab_treemap_rc = (RECT){ W - 566, 18, W - 482, 52 };
    tab_app_rc     = (RECT){ W - 668, 18, W - 574, 52 };

    int title_right = (g_app_cnt > 0 ? tab_app_rc.left : tab_treemap_rc.left) - 12;
    if (title_right < 140) title_right = 140;

    RECT hr={64,10,title_right,38};
    SelectObject(mem,g_df_b); SetTextColor(mem,wb.text);
    DrawTextW(mem,path,-1,&hr,DT_SINGLELINE|DT_PATH_ELLIPSIS|DT_NOPREFIX|DT_VCENTER);
    char size[32]; fmt_gb(g_tot_bytes,size,sizeof(size));
    WCHAR status[220];
    if(g_scanning && g_active_tab == 0) {
        unsigned long long folders=0, files=0, seen=0; char seen_s[32]="0 B";
        if(g_disk_job) {
            folders=(unsigned long long)InterlockedCompareExchange64((volatile LONG64*)&g_disk_job->folders_seen,0,0);
            files=(unsigned long long)InterlockedCompareExchange64((volatile LONG64*)&g_disk_job->files_seen,0,0);
            seen=(unsigned long long)InterlockedCompareExchange64((volatile LONG64*)&g_disk_job->bytes_seen,0,0);
            fmt_gb((uint64_t)seen,seen_s,sizeof(seen_s));
        }
        if(g_cancel_requested) swprintf(status,220,L"Cancelling…   %llu folders   ·   %llu files   ·   %hs seen",folders,files,seen_s);
        else swprintf(status,220,L"Scanning in background…   %llu folders   ·   %llu files   ·   %hs seen",folders,files,seen_s);
    } else if(g_scan_note[0] && g_active_tab == 0) wcscpy(status,g_scan_note);
    else if (g_active_tab == 1) swprintf(status, 220, L"Disk Cleanup (Dry-Run)   ·   %d candidates", g_clean_cnt);
    else if (g_active_tab == 2) swprintf(status, 220, L"App Storage   ·   %d associated locations", g_app_cnt);
    else if (g_active_tab == 3) swprintf(status, 220, L"Worktree Manager (Read-Only)   ·   %d linked worktrees", g_wt_cnt);
    else swprintf(status,160,L"%hs   ·   %d items   ·   Scanned in %llu ms",size,child_count,g_scan_ms);
    RECT sub={64,39,title_right,62};
    SelectObject(mem,g_df_s); SetTextColor(mem,(g_scanning && g_active_tab == 0)?wb.accent_text:wb.muted);
    DrawTextW(mem,status,-1,&sub,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);

    if (g_app_cnt > 0) draw_pill(mem, tab_app_rc, L"App Storage", g_active_tab == 2, wb.text);
    draw_pill(mem, tab_treemap_rc, L"Treemap", g_active_tab == 0, wb.text);
    draw_pill(mem, tab_cleanup_rc, L"Disk Cleanup", g_active_tab == 1, wb.text);
    draw_pill(mem, tab_wt_rc, L"Worktrees", g_active_tab == 3, wb.text);
    draw_pill(mem, cleaner, (g_scanning && g_active_tab == 0) ? (g_cancel_requested ? L"Cancelling…" : L"Cancel scan") : L"Scan Cleanup", (g_scanning && g_active_tab == 0), wb.accent_text);
    draw_pill(mem, apps_btn_rc, L"Installed Apps", 0, wb.text);

    if (g_active_tab == 1) {
        DeleteObject(icons);
        paint_cleanup_view(mem, W, H, g_clean_rows, g_clean_cnt, 0);
        wb_finish_frame(hwnd, hdc, mem, W, H);
        EndPaint(hwnd, &ps);
        return;
    }
    if (g_active_tab == 2) {
        DeleteObject(icons);
        paint_cleanup_view(mem, W, H, g_app_rows, g_app_cnt, 1);
        wb_finish_frame(hwnd, hdc, mem, W, H);
        EndPaint(hwnd, &ps);
        return;
    }
    if (g_active_tab == 3) {
        DeleteObject(icons);
        paint_worktrees_view(mem, W, H);
        wb_finish_frame(hwnd, hdc, mem, W, H);
        EndPaint(hwnd, &ps);
        return;
    }

    if(g_scanning) {
        RECT track={64,68,W-196,72};
        SetDCBrushColor(mem,wb.panel); FillRect(mem,&track,GetStockObject(DC_BRUSH));
        int span=track.right-track.left;
        if(span>24 && !g_cancel_requested) {
            int barw=span/4, travel=span+barw;
            int left=(int)((GetTickCount64()/14)%(unsigned long long)travel)-barw;
            RECT fill=track;
            if(left<0){fill.left=track.left;fill.right=track.left+left+barw;}
            else {fill.left=track.left+left;fill.right=fill.left+barw;}
            if(fill.right>track.right)fill.right=track.right;
            if(fill.right>fill.left && fill.bottom>fill.top) {
                SetDCBrushColor(mem,wb.accent_hi); FillRect(mem,&fill,GetStockObject(DC_BRUSH));
            }
        }
        DeleteObject(icons);
        RECT msg={64,118,W-64,H-70};
        SelectObject(mem,g_df_b); SetTextColor(mem,wb.text);
        DrawTextW(mem,L"Scanning this folder on a background thread…",-1,&msg,DT_SINGLELINE|DT_TOP|DT_CENTER);
        SelectObject(mem,g_df_s); SetTextColor(mem,wb.muted);
        OffsetRect(&msg,0,30);
        DrawTextW(mem,L"You can keep using the window, switch to Disk Cleanup, cancel this scan, or go up while it runs.",-1,&msg,DT_SINGLELINE|DT_TOP|DT_CENTER);
        OffsetRect(&msg,0,24);
        DrawTextW(mem,L"F5 rescans   ·   Backspace goes up",-1,&msg,DT_SINGLELINE|DT_TOP|DT_CENTER);
        RECT help={18,H-36,W-16,H-6};
        DrawTextW(mem,L"Scans run off the UI thread and check cancellation between directory entries.",-1,&help,DT_SINGLELINE|DT_END_ELLIPSIS);
        wb_finish_frame(hwnd,hdc,mem,W,H);
        EndPaint(hwnd,&ps);
        return;
    }
    int sidebar=W>=760?278:0;
    ZeroMemory(ranking,sizeof(ranking));
    if(sidebar) {
        int x=W-sidebar;
        RECT title={x+8,78,W-20,106};
        SetTextColor(mem,wb.text);
        SelectObject(mem,g_df_b);
        DrawTextW(mem,child_count>128?L"Largest 128 items":L"Space used",-1,&title,DT_SINGLELINE);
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
            WCHAR name[260]={0}, bytes[40];
            MultiByteToWideChar(CP_UTF8,0,tile->name,-1,name,260);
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
    DrawTextW(mem,L"Largest 36 by size   ·   Open a folder to explore   ·   Backspace to go up   ·   F5 to refresh   ·   C for Disk Cleanup",-1,&help,DT_SINGLELINE|DT_END_ELLIPSIS);
    if(!g_tile_cnt) DrawTextW(mem,g_scan_note[0]?g_scan_note:L"No data available",-1,&rc,DT_SINGLELINE|DT_CENTER|DT_VCENTER);
    const COLORREF kPal[4] = {
        wb.selection,wb.panel,wb.surface,wb.panel
    };
    int rx=18,ry=76,rw=W-34-sidebar,rh=H-122;
    int lim = g_tile_cnt < 36 ? g_tile_cnt : 36;
    uint64_t rem=0;
    for(int i=0;i<lim;i++) rem+=g_tiles[i].bytes;
    for(int i=0;i<lim;i++) SetRectEmpty(&g_tiles[i].rc);
    if(rem<g_tot_bytes) {
        int shown=(int)(rw*((double)rem/g_tot_bytes)+0.5);
        RECT other={rx+shown+1,ry+1,rx+rw-1,ry+rh-1};
        rw=shown;
        if(!IsRectEmpty(&other)) {
            SetDCBrushColor(mem,wb.surface);
            FillRect(mem,&other,GetStockObject(DC_BRUSH));
            SetDCBrushColor(mem,wb.border);
            FrameRect(mem,&other,GetStockObject(DC_BRUSH));
            InflateRect(&other,-9,-8);
            if(other.right-other.left>46) {
                WCHAR rest[80];
                fmt_gb(g_tot_bytes-rem,size,sizeof(size));
                swprintf(rest,80,L"Other items\n%hs   ·   %.1f%%",size,100.0*(g_tot_bytes-rem)/g_tot_bytes);
                SelectObject(mem,g_df_s);
                SetTextColor(mem,wb.muted);
                DrawTextW(mem,rest,-1,&other,DT_WORDBREAK|DT_END_ELLIPSIS);
            }
        }
    }
    layout_tiles(0,lim,(RECT){rx,ry,rx+rw,ry+rh},rem);
    for(int i=0;i<lim;i++) {
        RECT tr=g_tiles[i].rc;
        if(IsRectEmpty(&tr)) continue;
        HBRUSH tb = CreateSolidBrush(i==selected_tile?wb.selection:kPal[i & 3]); FillRect(mem, &tr, tb); DeleteObject(tb);
        SetDCBrushColor(mem,i==selected_tile?wb.selection_rail:wb.border_control);
        FrameRect(mem,&tr,GetStockObject(DC_BRUSH));
        if ((tr.right - tr.left) > 54 && (tr.bottom - tr.top) > 26) {
            char sb[32]; fmt_gb(g_tiles[i].bytes,sb,sizeof(sb));
            WCHAR label[260]={0},value[64];
            MultiByteToWideChar(CP_UTF8,0,g_tiles[i].name,-1,label,260);
            swprintf(value,64,L"%hs   ·   %.1f%%",sb,100.0*g_tiles[i].bytes/g_tot_bytes);
            RECT line={tr.left+10,tr.top+7,tr.right-8,tr.bottom-3};
            int large=tr.right-tr.left>170 && tr.bottom-tr.top>78;
            SelectObject(mem,large?g_df_b:g_df_s);
            SetTextColor(mem,wb.text);
            DrawTextW(mem,label,-1,&line,DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
            line.top+=large?29:20;
            if(line.bottom-line.top>=18) {
                SelectObject(mem,g_df_s);
                SetTextColor(mem,i==selected_tile?wb.accent_text:wb.muted);
                DrawTextW(mem,value,-1,&line,DT_SINGLELINE|DT_END_ELLIPSIS);
            }
        }
    }

    wb_finish_frame(hwnd,hdc,mem,W,H);
    EndPaint(hwnd, &ps);
}

static int find_clean_row_at(POINT pt, CleanRow* rows, int count, int is_app_view, int* out_vis_pos) {
    int ly = is_app_view ? (76 + 66 + 34 + 26) : (76 + 66 + 38 + 26);
    if (pt.y < ly) return -1;
    int r = (pt.y - ly) / 44;
    int vis_idx[512]; int vis_cnt = 0;
    for (int i = 0; i < count && vis_cnt < 512; ++i) {
        if (is_app_view || clean_row_matches_filter(&rows[i], g_clean_filter)) vis_idx[vis_cnt++] = i;
    }
    int pos = g_clean_scroll + r;
    if (pos < 0 || pos >= vis_cnt) return -1;
    if (out_vis_pos) *out_vis_pos = pos;
    return vis_idx[pos];
}

static LRESULT CALLBACK disk_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_GETMINMAXINFO: ((MINMAXINFO*)lp)->ptMinTrackSize=(POINT){680,420}; return 0;
        case WM_SIZE: InvalidateRect(hwnd,NULL,FALSE); return 0;
        case WM_MOUSEWHEEL: {
            static int carry;
            int steps=wb_wheel_steps(&carry,wp);
            if(!steps) return 0;
            if (g_active_tab == 0) ranking_start-=steps;
            else if (g_active_tab == 3) g_wt_scroll -= steps;
            else g_clean_scroll -= steps;
            InvalidateRect(hwnd,NULL,FALSE); return 0;
        }
        case WM_KEYDOWN:
            if(wp==VK_F5) {
                if (g_active_tab == 1) request_clean = 2;
                else if (g_active_tab == 3) request_clean = 4;
                else disk_begin_scan(hwnd,g_cur_root);
                return 0;
            }
            if(wp==VK_BACK) return SendMessageW(hwnd,WM_RBUTTONDOWN,0,0);
            if(wp=='C') { if(g_scanning && g_active_tab == 0) disk_cancel_scan(hwnd); else { g_active_tab = 1; request_clean=2; } return 0; }
            if(wp=='W') { g_active_tab = 3; request_clean = 4; return 0; }
            if (g_active_tab == 3) {
                if (wp == VK_UP && g_wt_sel > 0) g_wt_sel--;
                if (wp == VK_DOWN) g_wt_sel++;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (g_active_tab != 0) {
                if (wp == VK_UP && g_clean_sel > 0) g_clean_sel--;
                if (wp == VK_DOWN) g_clean_sel++;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if(!g_tile_cnt) return 0;
            if(wp==VK_LEFT||wp==VK_UP) { if(selected_tile>0) selected_tile--; }
            if(wp==VK_RIGHT||wp==VK_DOWN) {
                if(selected_tile+1<g_tile_cnt&&selected_tile<35&&!IsRectEmpty(&g_tiles[selected_tile+1].rc)) selected_tile++;
            }
            if(wp==VK_RETURN&&g_tiles[selected_tile].is_dir) disk_begin_scan(hwnd,g_tiles[selected_tile].path);
            InvalidateRect(hwnd,NULL,FALSE);
            return 0;
        case WM_LBUTTONDBLCLK: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if (g_active_tab == 1 || g_active_tab == 2) {
                CleanRow* rows = (g_active_tab == 1) ? g_clean_rows : g_app_rows;
                int cnt = (g_active_tab == 1) ? g_clean_cnt : g_app_cnt;
                int idx = find_clean_row_at(pt, rows, cnt, g_active_tab == 2, NULL);
                if (idx >= 0) {
                    DWORD a = GetFileAttributesA(rows[idx].path);
                    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
                        g_active_tab = 0;
                        disk_begin_scan(hwnd, rows[idx].path);
                    }
                }
            } else if (g_active_tab == 3) {
                int idx = find_wt_row_at(pt, NULL);
                if (idx >= 0) {
                    DWORD a = GetFileAttributesA(g_wt_rows[idx].path);
                    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
                        g_active_tab = 0;
                        disk_begin_scan(hwnd, g_wt_rows[idx].path);
                    }
                }
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if (PtInRect(&apps_btn_rc, pt)) { launch_installed_apps(hwnd); return 0; }
            if (g_app_cnt > 0 && PtInRect(&tab_app_rc, pt)) { g_active_tab = 2; g_clean_scroll = 0; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (PtInRect(&tab_treemap_rc, pt)) { g_active_tab = 0; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if (PtInRect(&tab_cleanup_rc, pt)) {
                g_active_tab = 1;
                if (g_clean_cnt == 0) request_clean = 2;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (PtInRect(&tab_wt_rc, pt)) {
                g_active_tab = 3;
                if (g_wt_cnt == 0) request_clean = 4;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if(PtInRect(&cleaner,pt)) {
                if(g_scanning && g_active_tab == 0) disk_cancel_scan(hwnd);
                else { g_active_tab = 1; request_clean = 2; }
                return 0;
            }
            if(PtInRect(&parent_button,pt)) return SendMessageW(hwnd,WM_RBUTTONDOWN,0,0);

            if (g_active_tab == 3) {
                for (int i = 0; i < 6; ++i) {
                    if (PtInRect(&wt_filter_rc[i], pt)) { g_wt_filter = i; g_wt_scroll = 0; g_wt_sel = 0; InvalidateRect(hwnd, NULL, FALSE); return 0; }
                }
                if (PtInRect(&wt_scan_rc, pt)) { request_clean = 4; return 0; }
                if (PtInRect(&wt_review_rc, pt)) { show_worktree_policy_dialog(hwnd); return 0; }
                int vp = 0;
                int idx = find_wt_row_at(pt, &vp);
                if (idx >= 0) { g_wt_sel = vp; InvalidateRect(hwnd, NULL, FALSE); }
                return 0;
            }

            if (g_active_tab == 1) {
                for (int i = 0; i < 6; ++i) {
                    if (PtInRect(&clean_filter_rc[i], pt)) { g_clean_filter = i; g_clean_scroll = 0; g_clean_sel = 0; InvalidateRect(hwnd, NULL, FALSE); return 0; }
                }
                if (PtInRect(&clean_scan_rc, pt)) { request_clean = 2; return 0; }
                if (PtInRect(&clean_games_rc, pt)) { request_clean = 3; return 0; }
                if (PtInRect(&clean_review_rc, pt)) { show_review_plan_dialog(hwnd); return 0; }
                int vp = 0;
                int idx = find_clean_row_at(pt, g_clean_rows, g_clean_cnt, 0, &vp);
                if (idx >= 0) {
                    g_clean_sel = vp;
                    if (strcmp(g_clean_rows[idx].action, "review_only") != 0 &&
                        strcmp(g_clean_rows[idx].action, "hibernation_hint") != 0) {
                        g_clean_rows[idx].selected = !g_clean_rows[idx].selected;
                    }
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            if (g_active_tab == 2) {
                int vp = 0;
                int idx = find_clean_row_at(pt, g_app_rows, g_app_cnt, 1, &vp);
                if (idx >= 0) { g_clean_sel = vp; InvalidateRect(hwnd, NULL, FALSE); }
                return 0;
            }

            for(int i=0;i<10;i++) if(PtInRect(&ranking[i],pt)&&ranking_start+i>=0&&ranking_start+i<g_tile_cnt) {
                selected_tile=ranking_start+i;
                if(g_tiles[selected_tile].is_dir) disk_begin_scan(hwnd,g_tiles[selected_tile].path);
                InvalidateRect(hwnd,NULL,FALSE);
                return 0;
            }
            for (int i = 0; i < g_tile_cnt && i < 36; ++i) {
                if (PtInRect(&g_tiles[i].rc, pt)) {
                    selected_tile=i;
                    if(g_tiles[i].is_dir) disk_begin_scan(hwnd,g_tiles[i].path);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }
            return 0;
        }
        case WM_RBUTTONDOWN: {
            if (g_active_tab != 0) { g_active_tab = 0; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            char p[4096]; snprintf(p, sizeof(p), "%s", g_cur_root);
            size_t L = strlen(p); while (L > 3 && p[L - 1] == '\\') p[--L] = '\0';
            char* sl = strrchr(p, '\\');
            if (sl) { if (sl == p + 2 && p[1] == ':') sl[1] = '\0'; else *sl = '\0'; disk_begin_scan(hwnd,p); }
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_SETTINGCHANGE: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case 0x0320:
            if(wb_refresh_colors()) {
                RedrawWindow(hwnd,NULL,NULL,RDW_INVALIDATE|RDW_ALLCHILDREN);
            }
            break;
        case WM_TIMER:
            if(wp==TIMER_DISK_POLL){ if(g_scanning) InvalidateRect(hwnd,NULL,FALSE); return 0; }
            break;
        case WM_APP_DISK_SCAN_DONE: {
            if((int)wp!=g_disk_generation||!g_scanning) return 0;
            DiskScanJob* j=(DiskScanJob*)lp;
            if(!j||j!=g_disk_job) return 0;
            g_disk_job=NULL;
            disk_finish_job(hwnd,j);
            free(j);
            return 0;
        }
        case WM_PAINT: paint_disk(hwnd); return 0;
        case WM_DESTROY: disk_stop_worker(hwnd); wb_drop_frame(hwnd); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int disk_messages(void);

int32_t wb_disk_ui_run_mode(const uint8_t* init_u8, size_t ilen, uint8_t initial_tab, uint8_t preview_mode) {
    (void)preview_mode;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED);
    char init_d[4096] = "C:\\";
    if (init_u8 && ilen > 0) { if(ilen>=sizeof(init_d)) return -1; size_t n=ilen; memcpy(init_d, init_u8, n); init_d[n] = '\0'; }
    snprintf(g_cur_root,sizeof(g_cur_root),"%s",init_d);
    g_active_tab = (initial_tab <= 3) ? (int)initial_tab : 0;
    g_scanning = (g_active_tab == 0) ? 1 : 0;

    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc; memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.style = CS_DBLCLKS; wc.lpfnWndProc = disk_wnd_proc; wc.hInstance = hi;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)); wc.lpszClassName = L"WinBloodDiskClass";
    wb_class_icons(&wc);
    RegisterClassExW(&wc);

    HWND hw = CreateWindowExW(0, L"WinBloodDiskClass", L"WinBlood Disk — Analyzer & Cleanup",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 1140, 700, NULL, NULL, hi, NULL);
    if (!hw) return -1;
    BOOL dark = wb.dark; DwmSetWindowAttribute(hw, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    g_df_b = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_df_s = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

    disk_window = hw;
    if (g_active_tab == 0) disk_begin_scan(hw, init_d);
    else if (g_active_tab == 1 && g_clean_cnt == 0) return 2;
    else if (g_active_tab == 3 && g_wt_cnt == 0) return 4;
    return disk_messages();
}

int32_t wb_disk_ui_run(const uint8_t* init_u8, size_t ilen, uint8_t preview_mode) {
    return wb_disk_ui_run_mode(init_u8, ilen, 0, preview_mode);
}

int32_t wb_disk_ui_continue(void) {
    return disk_messages();
}

int32_t wb_disk_show_clean(uint64_t count,uint64_t bytes) {
    WCHAR report[240];
    swprintf(report,240,L"%llu temporary files older than 24 hours   ·   %.1f MiB\n\nRead-only scan. No files were moved or deleted.",count,bytes/1048576.0);
    MessageBoxW(disk_window,report,L"Disk Cleaner",MB_OK|MB_ICONINFORMATION);
    return disk_messages();
}

static int disk_messages(void) {
    request_clean=0;
    MSG msg; while (!request_clean && GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    if(request_clean) return request_clean;
    if (g_df_b) DeleteObject(g_df_b); if (g_df_s) DeleteObject(g_df_s);
    return 0;
}
