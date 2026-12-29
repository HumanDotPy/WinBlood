#include "../../wb_native/c/theme.h"
// WinBlood Files — Narrow High-Speed Win32 File I/O & Tabbed Presentation Shim (`wb_files_*`)
// Pure Blood (`model.blood`, `ops.blood`, `files.blood`) owns natural sorting, long-path rules,
// Git repo detection, ZIP central-directory parsing, SHA-256 verification & batch-rename planning.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _CRT_SECURE_NO_WARNINGS
#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup")
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

static void copy_u8_z(const uint8_t* s, size_t n, char* out, size_t cap) {
    if (!out || cap == 0) return;
    if (!s || n == 0) { out[0] = '\0'; return; }
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = '\0';
}

#include "../../wb_native/c/path.h"

static uint64_t ft_to_unix(const FILETIME* ft) {
    uint64_t t = ((uint64_t)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    return (t > 116444736000000000ULL) ? ((t - 116444736000000000ULL) / 10000000ULL) : 0;
}

// ============================================================================
// 1. High-Speed Directory Listing (FindFirstFileExW + LARGE_FETCH + >260 paths)
// ============================================================================

int32_t wb_files_list_dir_tsv(const uint8_t* dir_u8, size_t dlen, uint8_t* out_buf, size_t out_cap) {
    if (!dir_u8 || dlen == 0 || !out_buf || out_cap < 32) return 0;
    char dir[4096]; if(dlen>=sizeof(dir)) return 0; copy_u8_z(dir_u8, dlen, dir, sizeof(dir));
    WCHAR wdir[1060], wpat[1080];
    if (!utf8_to_wide_ext(dir, wdir, 1060)) return 0;
    size_t wl = wcslen(wdir);
    if (wl > 0 && wdir[wl - 1] == L'\\') _snwprintf(wpat, 1079, L"%ls*", wdir);
    else _snwprintf(wpat, 1079, L"%ls\\*", wdir);
    wpat[1079] = L'\0';

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW(wpat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (hf == INVALID_HANDLE_VALUE) return 0;

    char* dst = (char*)out_buf;
    size_t pos = 0;
    do {
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')))
            continue;
        char un[780];
        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, un, sizeof(un) - 1, NULL, NULL) <= 0) continue;
        int is_d = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
        int is_h = (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) ? 1 : 0;
        uint64_t sz = is_d ? 0 : (((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
        uint64_t mt = ft_to_unix(&fd.ftLastWriteTime);
        if (pos + strlen(un) + 64 >= out_cap) break;
        pos += (size_t)snprintf(dst + pos, out_cap - pos, "%s\t%d\t%d\t%llu\t%llu\n",
            un, is_d, is_h, (unsigned long long)sz, (unsigned long long)mt);
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
    dst[pos] = '\0';
    return (int32_t)pos;
}

// ============================================================================
// 2. Parallel Multi-Worker Win32 SSD Batch Copier (Supports >260-char paths!)
// ============================================================================

typedef struct {
    WCHAR* src;
    WCHAR* dst;
    uint64_t size;
} CopyJob;

typedef struct {
    CopyJob* jobs;
    LONG     count;
    LONG     cap;
    volatile LONG next_idx;
    volatile LONG copied;
    volatile LONG failed;
    volatile LONGLONG bytes_copied;
} CopyPool;

// Reject reparse points at every destination component, including existing parents.
static int copy_directory(WCHAR *path,int create) {
    WCHAR *p=path;
    if(!wcsncmp(p,L"\\\\?\\",4)) p+=4;
    if(!wcsncmp(p,L"UNC\\",4) || !wcsncmp(p,L"\\\\",2)) {
        p=wcschr(p+(*p=='U'?4:2),'\\');
        if(!p) return 0;
        p=wcschr(p+1,'\\');
        if(!p) return 1;
    } else if(p[1]==':') p+=2;
    for(;*p;p++) {
        if(*p=='\\') continue;
        while(*p && *p!='\\') p++;
        WCHAR end=*p; *p=0;
        DWORD a=GetFileAttributesW(path);
        if(a==INVALID_FILE_ATTRIBUTES && create && CreateDirectoryW(path,NULL)) a=GetFileAttributesW(path);
        *p=end;
        if(a==INVALID_FILE_ATTRIBUTES || !(a&FILE_ATTRIBUTE_DIRECTORY) || (a&FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
        if(!end) break;
    }
    return 1;
}

static void collect_copy_tree(const WCHAR* sdir, WCHAR* ddir, CopyPool* pool, int depth) {
    if(depth>32 || wcslen(sdir)>1095) { pool->failed++; return; }
    WCHAR pat[1100];
    _snwprintf(pat, 1099, L"%ls\\*", sdir);
    pat[1099] = L'\0';
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if(hf==INVALID_HANDLE_VALUE && GetLastError()!=ERROR_FILE_NOT_FOUND) { pool->failed++; return; }
    if(!copy_directory(ddir,1)) { pool->failed++; if(hf!=INVALID_HANDLE_VALUE) FindClose(hf); return; }
    if(hf==INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')))
            continue;
        size_t len=wcslen(fd.cFileName);
        if((fd.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)||wcslen(sdir)+len>=1098||wcslen(ddir)+len>=1098) { pool->failed++; continue; }
        WCHAR cs[1100], cd[1100];
        _snwprintf(cs, 1099, L"%ls\\%ls", sdir, fd.cFileName); cs[1099] = L'\0';
        _snwprintf(cd, 1099, L"%ls\\%ls", ddir, fd.cFileName); cd[1099] = L'\0';
        if(!wb_extend(cs,1100)||!wb_extend(cd,1100)) { pool->failed++; continue; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            collect_copy_tree(cs, cd, pool, depth + 1);
        } else {
            if (pool->count >= pool->cap) {
                LONG ncap = pool->cap ? pool->cap * 2 : 1024;
                CopyJob* nj = (CopyJob*)realloc(pool->jobs, (size_t)ncap * sizeof(CopyJob));
                if (!nj) { pool->failed++; continue; }
                pool->jobs = nj; pool->cap = ncap;
            }
            pool->jobs[pool->count].src = _wcsdup(cs);
            pool->jobs[pool->count].dst = _wcsdup(cd);
            pool->jobs[pool->count].size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            pool->count++;
        }
    } while (FindNextFileW(hf, &fd));
    if(GetLastError()!=ERROR_NO_MORE_FILES) pool->failed++;
    FindClose(hf);
}

static DWORD WINAPI copy_worker_thr(LPVOID param) {
    CopyPool* pool = (CopyPool*)param;
    for (;;) {
        LONG i = InterlockedIncrement(&pool->next_idx) - 1;
        if (i >= pool->count) break;
        if (pool->jobs[i].src && pool->jobs[i].dst && CopyFileW(pool->jobs[i].src, pool->jobs[i].dst, TRUE)) {
            InterlockedIncrement(&pool->copied);
            InterlockedAdd64(&pool->bytes_copied, (LONGLONG)pool->jobs[i].size);
        } else {
            InterlockedIncrement(&pool->failed);
        }
    }
    return 0;
}

int32_t wb_files_parallel_copy(const uint8_t* src_u8, size_t slen, const uint8_t* dst_u8, size_t dlen, uint32_t workers, uint8_t* out_buf, size_t out_cap) {
    char s[4096], d[4096];
    if(!slen||!dlen||slen>=sizeof(s)||dlen>=sizeof(d)) return 0;
    copy_u8_z(src_u8, slen, s, sizeof(s));
    copy_u8_z(dst_u8, dlen, d, sizeof(d));
    WCHAR ws[1060], wd[1060];
    if (!utf8_to_wide_ext(s, ws, 1060) || !utf8_to_wide_ext(d, wd, 1060)) return 0;

    ULONGLONG t0 = GetTickCount64();
    CopyPool pool; memset(&pool, 0, sizeof(pool));
    DWORD attr = GetFileAttributesW(ws);
    // For a single file also check the parent chains, without creating them.
    if(attr!=INVALID_FILE_ATTRIBUTES&&!(attr&FILE_ATTRIBUTE_DIRECTORY)) {
        WCHAR *paths[]={ws,wd};
        for(int i=0;i<2;i++) {
            WCHAR parent[4096];DWORD len=GetFullPathNameW(paths[i],4096,parent,NULL);
            if(!len||len>=4096) return 0;
            WCHAR *leaf=wcsrchr(parent,'\\');
            if(!leaf) return 0;
            leaf[1]=0;
            if(!copy_directory(parent,0)) return 0;
        }
    }
    if(attr==INVALID_FILE_ATTRIBUTES || (attr&FILE_ATTRIBUTE_REPARSE_POINT)) pool.failed++;
    else if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        WCHAR a[4096],b[4096];
        DWORD na=GetFullPathNameW(ws,4096,a,NULL),nb=GetFullPathNameW(wd,4096,b,NULL);
        if(!na||!nb||na>=4096||nb>=4096||!copy_directory(ws,0)||
           (!_wcsnicmp(a,b,na)&&(!b[na]||b[na]=='\\'||a[na-1]=='\\'))) return 0;
        collect_copy_tree(ws, wd, &pool, 0);
    } else if (attr != INVALID_FILE_ATTRIBUTES) {
        pool.jobs = (CopyJob*)calloc(1, sizeof(CopyJob));
        if(!pool.jobs) return 0;
        pool.cap = 1; pool.count = 1;
        pool.jobs[0].src = _wcsdup(ws);
        pool.jobs[0].dst = _wcsdup(wd);
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(ws, GetFileExInfoStandard, &fad))
            pool.jobs[0].size = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    }

    if (workers < 1) workers = 1;
    if (workers > 12) workers = 12;
    if ((LONG)workers > pool.count && pool.count > 0) workers = (uint32_t)pool.count;

    HANDLE th[12]; uint32_t launched = 0;
    for (uint32_t w = 0; w < workers && pool.count > 0; ++w) {
        th[launched] = CreateThread(NULL, 0, copy_worker_thr, &pool, 0, NULL);
        if (th[launched]) launched++;
    }
    if(!launched) pool.failed+=pool.count;
    if (launched > 0) {
        WaitForMultipleObjects(launched, th, TRUE, INFINITE);
        for (uint32_t w = 0; w < launched; ++w) CloseHandle(th[w]);
    }
    ULONGLONG el = GetTickCount64() - t0;

    for (LONG i = 0; i < pool.count; ++i) { free(pool.jobs[i].src); free(pool.jobs[i].dst); }
    free(pool.jobs);

    int n = snprintf((char*)out_buf, out_cap,
        "{\"files_copied\":%ld,\"total_bytes\":%lld,\"elapsed_ms\":%llu,\"workers\":%u,\"failed\":%ld}",
        (long)pool.copied, (long long)pool.bytes_copied, (unsigned long long)el, (unsigned)launched, (long)pool.failed);
    return n > 0 ? n : 0;
}

// ============================================================================
// 3. Fast Native ZIP Packer (Zero PowerShell Overhead, Standard ZIP + CRC-32!)
// ============================================================================

static volatile LONG cancel_archive;
static uint32_t g_crc_tbl[256];
static int g_crc_ready = 0;
static void init_crc32(void) {
    if (g_crc_ready) return;
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
        g_crc_tbl[i] = c;
    }
    g_crc_ready = 1;
}
typedef struct {
    char *name;
    uint32_t crc,size,offset;
    WORD date,time;
    BOOL directory;
} ZipEntry;
typedef struct {
    HANDLE file;
    uint32_t offset,count,files,capacity;
    ZipEntry *entries;
    uint8_t buffer[262144];
} Zip;

static BOOL zip_write(Zip *z,const void *p,DWORD length) {
    DWORD wrote;
    if(InterlockedCompareExchange(&cancel_archive,0,0)) return FALSE;
    if(length>=UINT32_MAX-z->offset||!WriteFile(z->file,p,length,&wrote,NULL)||wrote!=length) return FALSE;
    z->offset+=length;
    return TRUE;
}
static BOOL zip_entry(Zip *z,const WCHAR *path,const char *name,BOOL directory,FILETIME timestamp) {
    if(z->count>=65534) return FALSE; // Stop before the ZIP64 count marker.
    if(z->count==z->capacity) {
        unsigned cap=z->capacity?2*z->capacity:256;
        ZipEntry *entries=realloc(z->entries,cap*sizeof(ZipEntry));
        if(!entries) return FALSE;
        z->entries=entries; z->capacity=cap;
    }
    ZipEntry *e=&z->entries[z->count++];
    *e=(ZipEntry){.name=_strdup(name),.offset=z->offset,.directory=directory};
    if(!e->name) return FALSE;
    FILETIME local;
    if(!FileTimeToLocalFileTime(&timestamp,&local)||!FileTimeToDosDateTime(&local,&e->date,&e->time))
        e->date=33;
    WORD length=(WORD)strlen(name);
    BYTE header[30]={0x50,0x4b,3,4,20,0,8,8}; // UTF-8, stored, sizes follow the stream
    memcpy(header+10,&e->time,2); memcpy(header+12,&e->date,2); memcpy(header+26,&length,2);
    if(!zip_write(z,header,30)||!zip_write(z,name,length)) return FALSE;
    if(!directory) {
        HANDLE f=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,NULL);
        if(f==INVALID_HANDLE_VALUE) return FALSE;
        BY_HANDLE_FILE_INFORMATION info;
        BOOL ok=GetFileInformationByHandle(f,&info)&&!(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)
            &&!info.nFileSizeHigh&&info.nFileSizeLow<UINT32_MAX-z->offset;
        uint32_t crc=UINT32_MAX;
        while(ok) {
            DWORD n=0;
            ok=ReadFile(f,z->buffer,sizeof(z->buffer),&n,NULL);
            if(!ok||!n) break;
            for(DWORD i=0;i<n;i++) crc=g_crc_tbl[(crc^z->buffer[i])&255]^(crc>>8);
            ok=zip_write(z,z->buffer,n);
            e->size+=n;
        }
        CloseHandle(f);
        if(!ok||e->size!=info.nFileSizeLow) return FALSE;
        e->crc=~crc;
        z->files++;
    }
    DWORD descriptor[]={0x08074b50,e->crc,e->size,e->size};
    return zip_write(z,descriptor,sizeof(descriptor));
}
static BOOL zip_tree(Zip *z,const WCHAR *root,const char *prefix,int depth) {
    if(depth>48) return FALSE;
    WCHAR path[1400];
    if(swprintf(path,1400,L"%ls\\*",root)<0) return FALSE;
    WIN32_FIND_DATAW fd;
    HANDLE find=FindFirstFileExW(path,FindExInfoBasic,&fd,FindExSearchNameMatch,NULL,FIND_FIRST_EX_LARGE_FETCH);
    if(find==INVALID_HANDLE_VALUE) return GetLastError()==ERROR_FILE_NOT_FOUND;
    BOOL ok=TRUE;
    do {
        if(!wcscmp(fd.cFileName,L".")||!wcscmp(fd.cFileName,L"..")) continue;
        char name[4096],rel[4096];
        BOOL dir=!!(fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY);
        if((fd.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)||
           !WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,fd.cFileName,-1,name,sizeof(name),NULL,NULL)||
           snprintf(rel,sizeof(rel),"%s%s%s",prefix,name,dir?"/":"")>=(int)sizeof(rel)||
           swprintf(path,1400,L"%ls\\%ls",root,fd.cFileName)<0||
           !zip_entry(z,path,rel,dir,fd.ftLastWriteTime)||
           (dir&&!zip_tree(z,path,rel,depth+1))) { ok=FALSE; break; }
    } while(FindNextFileW(find,&fd));
    ok=ok&&GetLastError()==ERROR_NO_MORE_FILES;
    FindClose(find);
    return ok;
}
static BOOL zip_finish(Zip *z) {
    DWORD start=z->offset;
    for(unsigned i=0;i<z->count;i++) {
        ZipEntry *e=&z->entries[i];
        WORD len=(WORD)strlen(e->name);
        BYTE h[46]={0x50,0x4b,1,2,20,0,20,0,8,8};
        memcpy(h+12,&e->time,2); memcpy(h+14,&e->date,2);
        memcpy(h+16,&e->crc,4); memcpy(h+20,&e->size,4); memcpy(h+24,&e->size,4);
        memcpy(h+28,&len,2); memcpy(h+42,&e->offset,4);
        if(e->directory) h[38]=FILE_ATTRIBUTE_DIRECTORY;
        if(!zip_write(z,h,46)||!zip_write(z,e->name,len)) return FALSE;
    }
    DWORD size=z->offset-start;
    BYTE end[22]={0x50,0x4b,5,6};
    memcpy(end+8,&z->count,2); memcpy(end+10,&z->count,2);
    memcpy(end+12,&size,4); memcpy(end+16,&start,4);
    return zip_write(z,end,22)&&FlushFileBuffers(z->file);
}
static int pack_folder(const WCHAR *root,const WCHAR *dest,char *report,size_t capacity) {
    DWORD attr=GetFileAttributesW(root);
    if(attr==INVALID_FILE_ATTRIBUTES||!(attr&FILE_ATTRIBUTE_DIRECTORY)||(attr&FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
    Zip *z=calloc(1,sizeof(*z));
    if(!z) return 0;
    ULONGLONG then=GetTickCount64();
    int result=0;
    init_crc32();
    z->file=CreateFileW(dest,GENERIC_WRITE|DELETE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
    if(z->file!=INVALID_HANDLE_VALUE) {
        if(zip_tree(z,root,"",0)&&zip_finish(z))
            result=snprintf(report,capacity,"{\"files_packed\":%u,\"out_bytes\":%u,\"elapsed_ms\":%llu}",
                z->files,z->offset,GetTickCount64()-then);
        else {
            // Delete only the object created by this operation, never a replacement path.
            FILE_DISPOSITION_INFO disposition={TRUE};
            SetFileInformationByHandle(z->file,FileDispositionInfo,&disposition,sizeof(disposition));
        }
        CloseHandle(z->file);
    }
    for(unsigned i=0;i<z->count;i++) free(z->entries[i].name);
    free(z->entries); free(z);
    return result;
}
int32_t wb_files_pack_zip(const uint8_t* src,size_t slen,const uint8_t* dest,size_t len,uint8_t* buf,size_t cap) {
    char s[4096],o[4096];
    WCHAR root[1060],out[1060];
    if(slen>=sizeof(s)||len>=sizeof(o)) return 0;
    copy_u8_z(src,slen,s,sizeof(s));
    copy_u8_z(dest,len,o,sizeof(o));
    if(!utf8_to_wide_ext(s,root,1060)||!utf8_to_wide_ext(o,out,1060)) return 0;
    return pack_folder(root,out,(char*)buf,cap);
}

// ============================================================================
// 4. Decoupled Native Win32 Tabbed File Manager UI (`WinBlood Files`)
// ============================================================================

#define MAX_FM_ROWS  65536
#define MAX_FM_TABS  12
#define FM_ADDR_ID   4001
#define FM_FIND_ID   4002

typedef struct {
    char     name[780];
    char     ext[24];
    uint8_t  is_dir;
    uint8_t  is_hidden;
    uint8_t  special;       // 0=ordinary, 1 Desktop, 2 Downloads, 3 Documents, 4 Pictures, 5 Music, 6 Videos
    uint8_t  size_known;    // 1 when folder size has been calculated or archive folder has aggregated size
    uint64_t size_bytes;
    uint64_t comp_size;
    uint16_t arch_method;
    uint64_t mtime_unix;
    char     arch_full[512];
} FmRow;

typedef struct {
    char path[4096];
    char label[780];
    char git_branch[64];
    int  scroll_y;
    int  sel_idx;
    char history[16][4096];
    int  current, count;
    int  is_archive;
    char archive_path[4096];
    char archive_subdir[512];
    char archive_fmt[16];
} FmTab;

typedef struct { RECT rc; int id; } FmHit;

static HANDLE archive_worker;
static WCHAR archive_source[1400];
static BOOL close_after_archive;
static HWND   g_fm_hwnd = NULL, g_fm_addr = NULL, g_fm_find = NULL;
static int    g_fm_dpi = 96;
static HFONT  g_fm_fb = NULL, g_fm_fn = NULL, g_fm_fs = NULL;
static HBRUSH g_fm_bg = NULL, g_fm_inp = NULL;

static FmTab  g_tabs[MAX_FM_TABS];
static int    g_tab_cnt = 0, g_tab_cur = 0;
static char   g_closed_tabs[8][4096];
static int    g_closed_cnt = 0;

static FmRow* g_rows = NULL;
static int row_capacity;

// Keep the row addresses stable while committing storage in 256-row blocks.
static int fm_commit_rows(int count) {
    int needed=(count+255)&~255;
    if(needed==row_capacity) return 1;
    if(needed>row_capacity) {
        if(!VirtualAlloc(g_rows+row_capacity,(needed-row_capacity)*sizeof(FmRow),MEM_COMMIT,PAGE_READWRITE)) return 0;
    } else if(!VirtualFree(g_rows+needed,(row_capacity-needed)*sizeof(FmRow),MEM_DECOMMIT)) return 0;
    row_capacity=needed;
    return 1;
}
static int    g_row_cnt = 0;
static int*   g_vis = NULL;
static int    g_vis_cnt = 0;
static int    g_sort_col = 0, g_sort_desc = 0, g_show_hidden = 0;
static char   g_find_lo[128] = "";
static char   g_status[256] = "Ready";
static RECT back_rc, forward_rc, refresh_rc, hidden_rc;

static FmHit  g_tab_hits[MAX_FM_TABS + 1]; static int g_tab_hit_cnt = 0;
static FmHit  g_nav_hits[32];              static int g_nav_hit_cnt = 0;
static char   g_nav_paths[32][512];
static char   g_nav_labels[32][64];
static WCHAR nav_icon[32];
static uint8_t nav_special[32];
static char   g_special_paths[7][512];
static int    g_nav_total = 0;
static RECT   g_rc_up, g_rc_newdir, g_rc_term, disk_rc, g_rc_list_area;

static inline int fsc(int px) { return MulDiv(px, g_fm_dpi, 96); }

static int nat_cmp_c(const char* a, const char* b) {
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            unsigned long long va = 0, vb = 0;
            while (isdigit((unsigned char)*a)) va = va * 10 + (unsigned)(*a++ - '0');
            while (isdigit((unsigned char)*b)) vb = vb * 10 + (unsigned)(*b++ - '0');
            if (va != vb) return va < vb ? -1 : 1;
            continue;
        }
        int ca = tolower((unsigned char)*a++), cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return *a ? 1 : (*b ? -1 : 0);
}

static int fm_cmp(const void* pa, const void* pb) {
    const FmRow* a = &g_rows[*(const int*)pa];
    const FmRow* b = &g_rows[*(const int*)pb];
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    int c = 0;
    if (g_sort_col == 1) c = (a->size_bytes < b->size_bytes) ? -1 : (a->size_bytes > b->size_bytes ? 1 : nat_cmp_c(a->name, b->name));
    else if (g_sort_col == 2) c = (a->mtime_unix < b->mtime_unix) ? -1 : (a->mtime_unix > b->mtime_unix ? 1 : nat_cmp_c(a->name, b->name));
    else if (g_sort_col == 3) { c = _stricmp(a->ext, b->ext); if (!c) c = nat_cmp_c(a->name, b->name); }
    else c = nat_cmp_c(a->name, b->name);
    return g_sort_desc ? -c : c;
}

// Selection tracks source rows so resorting cannot redirect an operation.
static BYTE picked[MAX_FM_ROWS];
static int pick_count,anchor;
static void fm_clear_selection(void) {
    if(pick_count) memset(picked,0,(size_t)g_row_cnt);
    pick_count=0;
}
static void fm_select(int index,int toggle,int extend) {
    if(index<0||index>=g_vis_cnt) return;
    if(!toggle) fm_clear_selection();
    if(!extend||anchor<0||anchor>=g_vis_cnt) anchor=index;
    int first=anchor<index?anchor:index,last=anchor>index?anchor:index;
    for(int i=first;i<=last;i++) {
        BYTE *p=&picked[g_vis[i]];
        if(!*p) { *p=1; pick_count++; }
        else if(toggle&&!extend) { *p=0; pick_count--; }
    }
    g_tabs[g_tab_cur].sel_idx=index;
    if(pick_count&&!picked[g_vis[index]]) {
        for(int i=0;i<g_vis_cnt;i++) if(picked[g_vis[i]]) { g_tabs[g_tab_cur].sel_idx=i; break; }
    }
}
static void fm_rebuild_vis(void) {
    int focus=g_tabs[g_tab_cur].sel_idx;
    int row=focus>=0&&focus<g_vis_cnt?g_vis[focus]:-1;
    int old_anchor=anchor>=0&&anchor<g_vis_cnt?g_vis[anchor]:-1;
    g_vis_cnt = 0;
    for (int i = 0; i < g_row_cnt; ++i) {
        if (!g_show_hidden && g_rows[i].is_hidden) { picked[i]=0; continue; }
        if (g_find_lo[0]) {
            char lo[780]; size_t j = 0;
            for (; g_rows[i].name[j] && j < sizeof(lo)-1; ++j) lo[j] = (char)tolower((unsigned char)g_rows[i].name[j]);
            lo[j] = '\0';
            if (!strstr(lo, g_find_lo)) { picked[i]=0; continue; }
        }
        g_vis[g_vis_cnt++] = i;
    }
    g_tabs[g_tab_cur].scroll_y=0;
    if (g_vis_cnt > 1) qsort(g_vis, (size_t)g_vis_cnt, sizeof(int), fm_cmp);
    int kept=0;
    anchor=g_tabs[g_tab_cur].sel_idx=0;
    for(int i=0;i<g_vis_cnt;i++) {
        if(g_vis[i]==row) g_tabs[g_tab_cur].sel_idx=i;
        if(g_vis[i]==old_anchor) anchor=i;
        kept+=picked[g_vis[i]];
    }
    pick_count=kept;
    if(!pick_count&&g_vis_cnt) fm_select(g_tabs[g_tab_cur].sel_idx,0,0);
    else if(pick_count&&!picked[g_vis[g_tabs[g_tab_cur].sel_idx]]) {
        for(int i=0;i<g_vis_cnt;i++) if(picked[g_vis[i]]) { g_tabs[g_tab_cur].sel_idx=i; break; }
    }
}

static void fm_detect_git(const char* dir, char* out, size_t cap) {
    out[0] = '\0';
    char cur[4096]; snprintf(cur, sizeof(cur), "%s", dir);
    for (int d = 0; d < 6 && cur[0]; ++d) {
        char hp[4120]; snprintf(hp, sizeof(hp), "%s\\.git\\HEAD", cur);
        FILE* fp = fopen(hp, "rb");
        if (fp) {
            char ln[128] = ""; fgets(ln, sizeof(ln) - 1, fp); fclose(fp);
            size_t L = strlen(ln); while (L > 0 && (ln[L - 1] == '\r' || ln[L - 1] == '\n')) ln[--L] = '\0';
            if (strncmp(ln, "ref: refs/heads/", 16) == 0) snprintf(out, cap, "%s", ln + 16);
            else if (L >= 8) snprintf(out, cap, "%.8s", ln);
            return;
        }
        char* sl = strrchr(cur, '\\');
        if (!sl || sl <= cur + 2) break;
        *sl = '\0';
    }
}

enum { ADDRESS, NEW_FOLDER, RENAME_ITEM };
static int address_mode;
static WCHAR rename_source[1400];

static int fm_row_path(int row,WCHAR *path,int cap) {
    FmTab *t=&g_tabs[g_tab_cur];
    if(row<0||row>=g_vis_cnt) return 0;
    int n=utf8_to_wide_ext(t->path,path,cap);
    if(!n||n+2>=cap) return 0;
    if(path[n-1]!=L'\\') path[n++]=L'\\';
    return MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,g_rows[g_vis[row]].name,-1,path+n,cap-n)>0 && wb_extend(path,cap);
}
static int fm_item_path(WCHAR *path,int cap) {
    return fm_row_path(g_tabs[g_tab_cur].sel_idx,path,cap);
}
static HICON file_icon,folder_icon;
static void fm_fmt_sz(uint64_t b, char* out, size_t cap);
static void fm_draw_box(HDC m, RECT r, int rad, COLORREF f, COLORREF b);
static int fm_is_browsable_archive(const char* ext) {
    return _stricmp(ext, "zip") == 0 || _stricmp(ext, "7z") == 0 || _stricmp(ext, "rar") == 0;
}
#include "files_copy_mgr.h"
#include "files_preview.h"
static void fm_load_dir(const char* input);
#include "files_history.h"
#include "files_dialogs.h"

static void fm_load_archive_internal(const char* arch_path, const char* subdir) {
    InterlockedIncrement(&g_fsize_gen);
    FmTab *tab = &g_tabs[g_tab_cur];
    char virtual_path[4640];
    snprintf(virtual_path, sizeof(virtual_path), "%s!%s", arch_path, subdir ? subdir : "");
    address_mode = 0;
    if (!tab->count || strcmp(tab->history[tab->current], virtual_path)) {
        if (tab->count && tab->current == 15) {
            memmove(tab->history, tab->history + 1, 15 * sizeof(tab->history[0]));
        } else if (tab->count) tab->current++;
        snprintf(tab->history[tab->current], sizeof(tab->history[0]), "%s", virtual_path);
        tab->count = tab->current + 1;
        if (g_fm_find) SetWindowTextW(g_fm_find, L"");
    }
    tab->is_archive = 1;
    snprintf(tab->path, sizeof(tab->path), "%s", virtual_path);
    snprintf(tab->archive_path, sizeof(tab->archive_path), "%s", arch_path);
    snprintf(tab->archive_subdir, sizeof(tab->archive_subdir), "%s", subdir ? subdir : "");
    tab->git_branch[0] = '\0';
    const char* bn = strrchr(arch_path, '\\');
    snprintf(tab->label, sizeof(tab->label), "%s%s%s", (bn && bn[1]) ? bn + 1 : arch_path,
             (subdir && subdir[0]) ? " / " : "", (subdir && subdir[0]) ? subdir : "");

    WCHAR warch[1200] = L"", wsub[512] = L"", cmd[2048] = L"";
    MultiByteToWideChar(CP_UTF8, 0, arch_path, -1, warch, 1199);
    MultiByteToWideChar(CP_UTF8, 0, subdir ? subdir : "", -1, wsub, 511);
    _snwprintf(cmd, ARRAYSIZE(cmd) - 1, L"archive-browse \"%ls\" \"%ls\" --tsv", warch, wsub);
    cmd[ARRAYSIZE(cmd) - 1] = L'\0';

    fm_clear_selection(); g_vis_cnt = 0; g_row_cnt = 0;
    char* out = NULL; size_t olen = 0;
    int ec = fm_run_self_cli(cmd, &out, &olen, 20000);
    unsigned long long tot_entries = 0;
    snprintf(tab->archive_fmt, sizeof(tab->archive_fmt), "archive");
    if (ec == 0 && out) {
        char* p = out;
        while (*p) {
            char* nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            size_t ll = strlen(p);
            if (ll > 0 && p[ll - 1] == '\r') p[--ll] = '\0';
            if (strncmp(p, "HEADER\t", 7) == 0) {
                char* c1 = p + 7;
                char* c2 = strchr(c1, '\t');
                if (c2) {
                    *c2++ = '\0';
                    snprintf(tab->archive_fmt, sizeof(tab->archive_fmt), "%s", c1);
                    char* c3 = strchr(c2, '\t');
                    if (c3) tot_entries = strtoull(c3 + 1, NULL, 10);
                }
            } else if (*p) {
                char* cols[8] = {0};
                int nc = 0;
                char* cur = p;
                while (nc < 8 && cur) {
                    cols[nc++] = cur;
                    char* tb = strchr(cur, '\t');
                    if (tb) { *tb = '\0'; cur = tb + 1; }
                    else cur = NULL;
                }
                if (nc >= 7 && g_row_cnt < MAX_FM_ROWS && (g_row_cnt < row_capacity || fm_commit_rows(g_row_cnt + 1))) {
                    FmRow* r = &g_rows[g_row_cnt++];
                    memset(r, 0, sizeof(*r));
                    snprintf(r->name, sizeof(r->name), "%s", cols[0]);
                    snprintf(r->arch_full, sizeof(r->arch_full), "%s", cols[1]);
                    r->is_dir = (cols[2][0] == '1') ? 1 : 0;
                    r->comp_size = strtoull(cols[3], NULL, 10);
                    r->size_bytes = strtoull(cols[4], NULL, 10);
                    r->size_known = (r->size_bytes > 0 || !r->is_dir) ? 1 : 0;
                    r->arch_method = (uint16_t)strtoul(cols[5], NULL, 10);
                    r->mtime_unix = strtoull(cols[6], NULL, 10);
                    if (!r->is_dir) {
                        const char* dot = strrchr(r->name, '.');
                        if (dot && dot[1]) snprintf(r->ext, sizeof(r->ext), "%s", dot + 1);
                    }
                }
            }
            if (!nl) break;
            p = nl + 1;
        }
    }
    free(out);
    tab->scroll_y = 0;
    tab->sel_idx = 0;
    fm_rebuild_vis();
    if (ec != 0) {
        snprintf(g_status, sizeof(g_status), "Could not browse archive (corrupt, encrypted, or unsupported format).");
    } else {
        snprintf(g_status, sizeof(g_status), "Archive [%s]: %d items shown (%llu total entries)  ·  Space to preview, right-click to extract",
                 tab->archive_fmt, g_vis_cnt, tot_entries);
    }
    if (g_fm_addr) {
        WCHAR wa[1024] = {0}; MultiByteToWideChar(CP_UTF8, 0, virtual_path, -1, wa, 1023);
        SetWindowTextW(g_fm_addr, wa);
    }
    if (g_preview_open) fm_preview_request_current();
    if (g_fm_hwnd) InvalidateRect(g_fm_hwnd, NULL, FALSE);
}

static void fm_load_dir(const char* input) {
    // Support virtual archive folder navigation (`archive.zip!subdir`) seamlessly in history & tabs!
    const char* bang = strchr(input, '!');
    if (bang && bang > input) {
        char ap[4096], sub[512];
        size_t al = (size_t)(bang - input);
        if (al < sizeof(ap)) {
            memcpy(ap, input, al); ap[al] = '\0';
            snprintf(sub, sizeof(sub), "%s", bang + 1);
            fm_load_archive_internal(ap, sub);
            return;
        }
    }
    InterlockedIncrement(&g_fsize_gen);
    // Reload may originate from the active tab itself.
    char dir[4096];
    WCHAR wdir[1060], wpat[1080];
    if(snprintf(dir,sizeof(dir),"%s",input)>=(int)sizeof(dir)||!utf8_to_wide_ext(dir,wdir,1060)||wcslen(wdir)>1023) {
        strcpy(g_status,"Could not open folder. Path exceeds the 1023-character navigation limit."); return;
    }
    address_mode=0;
    FmTab *tab=&g_tabs[g_tab_cur];
    tab->is_archive = 0;
    tab->archive_path[0] = '\0';
    tab->archive_subdir[0] = '\0';
    tab->archive_fmt[0] = '\0';
    if(!tab->count || strcmp(tab->history[tab->current],dir)) {
        if(tab->count && tab->current==15) {
            memmove(tab->history,tab->history+1,15*sizeof(tab->history[0]));
        } else if(tab->count) tab->current++;
        strcpy(tab->history[tab->current],dir);
        tab->count=tab->current+1;
        if(g_fm_find) SetWindowTextW(g_fm_find,L"");
    }
    snprintf(g_tabs[g_tab_cur].path, sizeof(g_tabs[g_tab_cur].path), "%s", dir);
    const char* bn = strrchr(dir, '\\');
    snprintf(g_tabs[g_tab_cur].label, sizeof(g_tabs[g_tab_cur].label), "%s", (bn && bn[1]) ? bn + 1 : dir);
    fm_detect_git(dir, g_tabs[g_tab_cur].git_branch, sizeof(g_tabs[g_tab_cur].git_branch));


    size_t wl = wcslen(wdir);
    if (wl > 0 && wdir[wl - 1] == L'\\') _snwprintf(wpat, 1079, L"%ls*", wdir);
    else _snwprintf(wpat, 1079, L"%ls\\*", wdir);
    wpat[1079] = L'\0';

    fm_clear_selection(); g_vis_cnt=0;
    g_row_cnt = 0;
    int limited=0,read_error=0;
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW(wpat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if(hf==INVALID_HANDLE_VALUE) read_error=GetLastError()!=ERROR_FILE_NOT_FOUND;
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')))
                continue;
            if (g_row_cnt >= MAX_FM_ROWS || (g_row_cnt==row_capacity && !fm_commit_rows(g_row_cnt+1))) { limited=1; break; }
            FmRow* r = &g_rows[g_row_cnt];
            if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, r->name, sizeof(r->name) - 1, NULL, NULL) <= 0) continue;
            r->is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
            r->is_hidden = (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) ? 1 : 0;
            r->special = 0;
            if(r->is_dir) {
                char full[4096]; size_t dl=strlen(dir);
                snprintf(full,sizeof(full),"%s%s%s",dir,(dl&&dir[dl-1]=='\\')?"":"\\",r->name);
                for(int k=1;k<=6;k++) if(g_special_paths[k][0]&&_stricmp(full,g_special_paths[k])==0){ r->special=(uint8_t)k; break; }
            }
            r->size_bytes = r->is_dir ? 0 : (((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
            r->size_known = r->is_dir ? 0 : 1;
            r->comp_size = 0;
            r->arch_method = 0;
            r->arch_full[0] = '\0';
            r->mtime_unix = ft_to_unix(&fd.ftLastWriteTime);
            const char* dot = r->is_dir ? NULL : strrchr(r->name, '.');
            if (dot && dot[1]) snprintf(r->ext, sizeof(r->ext), "%s", dot + 1);
            else r->ext[0] = '\0';
            g_row_cnt++;
        } while (FindNextFileW(hf, &fd));
        read_error=GetLastError()!=ERROR_NO_MORE_FILES;
        FindClose(hf);
    }
    if(row_capacity>g_row_cnt+512) fm_commit_rows(g_row_cnt);
    g_tabs[g_tab_cur].scroll_y = 0;
    g_tabs[g_tab_cur].sel_idx = 0;
    fm_rebuild_vis();
    snprintf(g_status, sizeof(g_status), "%d items%s%s",g_vis_cnt,
        g_tabs[g_tab_cur].git_branch[0] ? "  ·  git: " : "", g_tabs[g_tab_cur].git_branch);
    if(limited) snprintf(g_status,sizeof(g_status),"Showing the first %d entries",g_row_cnt);
    else if(read_error) strcpy(g_status,"Could not read this folder.");
    if (g_fm_addr) {
        WCHAR wa[1024]={0}; MultiByteToWideChar(CP_UTF8, 0, dir, -1, wa, 1024);
        SetWindowTextW(g_fm_addr, wa);
    }
    if (g_preview_open) fm_preview_request_current();
    if (g_fm_hwnd) InvalidateRect(g_fm_hwnd, NULL, FALSE);
}

#include "files_transfer.h"
static void fm_init_nav(void) {
    g_nav_total = 0;
    memset(nav_special,0,sizeof(nav_special));
    memset(g_special_paths,0,sizeof(g_special_paths));
    const KNOWNFOLDERID *ids[]={&FOLDERID_Profile,&FOLDERID_Desktop,&FOLDERID_Downloads,
        &FOLDERID_Documents,&FOLDERID_Pictures,&FOLDERID_Music,&FOLDERID_Videos,&FOLDERID_OneDrive};
    const WCHAR symbols[]={0xe80f,0xe7f4,0xe896,0xe8a5,0xe91b,0xe8d6,0xe714,0xe753};
    const char *labels[]={"Home","Desktop","Downloads","Documents","Pictures","Music","Videos","OneDrive"};
    for(int i=0;i<8;i++) {
        PWSTR path=NULL;
        if(SUCCEEDED(SHGetKnownFolderPath(ids[i],0,NULL,&path)) && path) {
            // OneDrive is strictly passive-only: show ONLY if the local directory already exists on disk!
            DWORD oa = (i == 7) ? GetFileAttributesW(path) : FILE_ATTRIBUTE_DIRECTORY;
            if(oa != INVALID_FILE_ATTRIBUTES && (oa & FILE_ATTRIBUTE_DIRECTORY) &&
               WideCharToMultiByte(CP_UTF8,0,path,-1,g_nav_paths[g_nav_total],512,NULL,NULL)) {
                nav_icon[g_nav_total]=symbols[i];
                if(i>=1&&i<=6){ nav_special[g_nav_total]=(uint8_t)i; snprintf(g_special_paths[i],sizeof(g_special_paths[i]),"%s",g_nav_paths[g_nav_total]); }
                strcpy(g_nav_labels[g_nav_total++],labels[i]);
            }
        }
        CoTaskMemFree(path);
    }
    nav_icon[g_nav_total]=0xe74d;
    g_nav_paths[g_nav_total][0]='\0';
    strcpy(g_nav_labels[g_nav_total++],"Recycle Bin");
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26 && g_nav_total < 32; ++i) {
        if (!(mask & (1U << i))) continue;
        WCHAR wroot[4] = { (WCHAR)(L'A' + i), L':', L'\\', L'\0' };
        UINT dtype = GetDriveTypeW(wroot);
        WCHAR wvol[64] = L"";
        char vol_u8[64] = "";
        if (dtype != DRIVE_REMOTE && GetVolumeInformationW(wroot, wvol, ARRAYSIZE(wvol), NULL, NULL, NULL, NULL, 0) && wvol[0]) {
            WideCharToMultiByte(CP_UTF8, 0, wvol, -1, vol_u8, sizeof(vol_u8) - 1, NULL, NULL);
        }
        const char* prefix = "Drive";
        if (dtype == DRIVE_REMOVABLE) { nav_icon[g_nav_total] = 0xe88e; prefix = "USB"; }
        else if (dtype == DRIVE_REMOTE) { nav_icon[g_nav_total] = 0xe968; prefix = "Net"; }
        else if (dtype == DRIVE_CDROM) { nav_icon[g_nav_total] = 0xe958; prefix = "Disc"; }
        else { nav_icon[g_nav_total] = 0xeda2; prefix = "Local"; }
        char root[8]; snprintf(root, sizeof(root), "%c:\\", 'A' + i);
        if (vol_u8[0]) snprintf(g_nav_labels[g_nav_total], 64, "%s (%c:)", vol_u8, 'A' + i);
        else snprintf(g_nav_labels[g_nav_total], 64, "%s (%c:)", prefix, 'A' + i);
        snprintf(g_nav_paths[g_nav_total], 512, "%s", root);
        g_nav_total++;
    }
}

static void fm_draw_box(HDC m, RECT r, int rad, COLORREF f, COLORREF b) {
    HBRUSH br = CreateSolidBrush(f); HPEN pn = CreatePen(PS_SOLID, 1, b);
    HGDIOBJ ob = SelectObject(m, br), op = SelectObject(m, pn);
    if(!wb.radius) rad=0;
    RoundRect(m, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(m, ob); SelectObject(m, op); DeleteObject(br); DeleteObject(pn);
}

static COLORREF fm_special_color(uint8_t kind) {
    if(wb.dark) {
        switch(kind) {
            case 2: return RGB(69,184,166);   // Downloads: teal
            case 1: return RGB(85,183,200);   // Desktop: cyan
            case 3: return RGB(154,174,201);  // Documents: slate
            case 4: return RGB(111,159,232);  // Pictures: blue
            case 5: return RGB(224,124,109);  // Music: coral
            case 6: return RGB(157,134,222);  // Videos: violet
        }
    } else {
        switch(kind) {
            case 2: return RGB(12,124,117);
            case 1: return RGB(11,115,135);
            case 3: return RGB(82,103,128);
            case 4: return RGB(46,99,184);
            case 5: return RGB(179,74,60);
            case 6: return RGB(104,70,165);
        }
    }
    return wb.muted;
}
// Restrained semantic outline icons for the six special folders. Ordinary
// folders keep the stock Windows icon; only the outline carries colour.
static void fm_draw_special_folder(HDC m, RECT box, uint8_t kind) {
    if(kind<1||kind>6) return;
    int w=box.right-box.left, h=box.bottom-box.top;
    if(w<8||h<8) return;
    int l=box.left+w/16, t=box.top+h/8, r=box.right-w/16, b=box.bottom-h/8;
    POINT p[7]={
        {l,t+h*2/16},{l+w*5/16,t+h*2/16},{l+w*7/16,t+h*4/16},{r,t+h*4/16},
        {r,b},{l,b},{l,t+h*2/16}
    };
    int pw=fsc(1); if(pw<1) pw=1;
    HPEN pen=CreatePen(PS_SOLID,pw,fm_special_color(kind));
    HGDIOBJ op=SelectObject(m,pen),ob=SelectObject(m,GetStockObject(NULL_BRUSH));
    Polyline(m,p,7);
    SelectObject(m,ob); SelectObject(m,op); DeleteObject(pen);
}

static void fm_fmt_sz(uint64_t b, char* out, size_t cap) {
    if (b >= 1073741824ULL) snprintf(out, cap, "%.1f GB", (double)b / 1073741824.0);
    else if (b >= 1048576ULL) snprintf(out, cap, "%.1f MB", (double)b / 1048576.0);
    else if (b >= 1024ULL) snprintf(out, cap, "%llu KB", (unsigned long long)(b / 1024ULL));
    else snprintf(out, cap, "%llu B", (unsigned long long)b);
}

static void fm_step(int delta) {
    FmTab *t=&g_tabs[g_tab_cur];
    if(t->current+delta<0 || t->current+delta>=t->count) return;
    t->current+=delta;
    fm_load_dir(t->history[t->current]);
}

static RECT headers[4];

static void fm_paint(HWND hwnd) {
    PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    HDC mem=wb_begin_frame(hwnd,hdc,W,H);
    if(!mem) { EndPaint(hwnd,&ps); return; }
    FillRect(mem, &rc, g_fm_bg);
    SetBkMode(mem, TRANSPARENT);

    HFONT icons=wb_symbols(fsc(16));
    FmTab *tab=&g_tabs[g_tab_cur];
    RECT chrome={0,fsc(40),W,fsc(128)};
    wb_fill_vertical(mem,&chrome,0,wb.surface_top,wb.surface_bottom);
    // 1. Tab Strip
    g_tab_hit_cnt = 0;
    int tx = fsc(10);
    int tab_width=(W-fsc(64))/(g_tab_cnt?g_tab_cnt:1);
    if(tab_width>fsc(222)) tab_width=fsc(222);
    for (int i = 0; i < g_tab_cnt; ++i) {
        RECT tr = { tx, fsc(6), tx + tab_width-fsc(4), fsc(39) };
        int act = (i == g_tab_cur);
        int drop_hl = (i == g_drop_tab_idx);
        fm_draw_box(mem, tr, fsc(6), drop_hl ? wb.selection : (act ? wb.raised : wb.bg),
                    drop_hl ? wb.selection_rail : (act ? wb.border_subtle : wb.bg));
        WCHAR wl[280]={0}; MultiByteToWideChar(CP_UTF8, 0, g_tabs[i].label, -1, wl, 280);
        DrawIconEx(mem,tr.left+fsc(10),tr.top+fsc(8),folder_icon,fsc(16),fsc(16),0,NULL,DI_NORMAL);
        if(g_tab_cnt>1) wb_symbol(mem,icons,(RECT){tr.right-fsc(28),tr.top,tr.right,tr.bottom},0xe711,wb.muted);
        RECT lr = { tr.left + fsc(34), tr.top, tr.right - fsc(30), tr.bottom };
        SelectObject(mem, act ? g_fm_fb : g_fm_fn); SetTextColor(mem, act ? wb.text : wb.muted);
        DrawTextW(mem, wl, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        g_tab_hits[g_tab_hit_cnt++] = (FmHit){ tr, i };
        tx += tab_width;
    }
    if (g_tab_cnt < MAX_FM_TABS) {
        RECT nr = { tx, fsc(6), tx + fsc(28), fsc(32) };
        fm_draw_box(mem, nr, fsc(6), wb.panel, wb.border_control);
        SelectObject(mem, g_fm_fb); SetTextColor(mem, wb.accent_text);
        DrawTextW(mem, L"+", -1, &nr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        g_tab_hits[g_tab_hit_cnt++] = (FmHit){ nr, 100 };
    }

    // Address and navigation, then commands for the active folder.
    back_rc=(RECT){fsc(8),fsc(48),fsc(42),fsc(80)};
    forward_rc=back_rc; OffsetRect(&forward_rc,fsc(40),0);
    g_rc_up=forward_rc; OffsetRect(&g_rc_up,fsc(40),0);
    refresh_rc=g_rc_up; OffsetRect(&refresh_rc,fsc(40),0);
    wb_symbol(mem,icons,back_rc,0xe72b,tab->current?wb.text:wb.text_disabled);
    wb_symbol(mem,icons,forward_rc,0xe72a,tab->current+1<tab->count?wb.text:wb.text_disabled);
    wb_symbol(mem,icons,g_rc_up,0xe74a,wb.text);
    wb_symbol(mem,icons,refresh_rc,0xe72c,wb.text);
    RECT address={fsc(174),fsc(47),W-fsc(238),fsc(81)};
    RECT filter={W-fsc(228),fsc(47),W-fsc(12),fsc(81)};
    fm_draw_box(mem,address,fsc(8),wb.panel,GetFocus()==g_fm_addr?wb.focus_ring:wb.border_control);
    fm_draw_box(mem,filter,fsc(8),wb.panel,GetFocus()==g_fm_find?wb.focus_ring:wb.border_control);
    wb_symbol(mem,icons,(RECT){filter.left,filter.top,filter.left+fsc(34),filter.bottom},0xe721,wb.muted);
    g_rc_newdir=(RECT){fsc(10),fsc(90),fsc(128),fsc(122)};
    g_rc_term=(RECT){fsc(134),fsc(90),fsc(292),fsc(122)};
    hidden_rc=(RECT){fsc(298),fsc(90),fsc(428),fsc(122)};
    disk_rc=(RECT){fsc(434),fsc(90),fsc(556),fsc(122)};
    g_rc_preview_btn=(RECT){fsc(562),fsc(90),fsc(676),fsc(122)};
    RECT actions[]={g_rc_newdir,g_rc_term,hidden_rc,disk_rc,g_rc_preview_btn};
    const WCHAR glyphs[]={0xe710,0xe756,0xe7b3,0xeda2,0xe8a0};
    const WCHAR *labels[]={L"New folder",L"Open in Terminal",L"Hidden items",L"Disk usage",L"Preview"};
    SelectObject(mem,g_fm_fn); SetTextColor(mem,wb.text);
    for(int k=0;k<5;k++) {
        RECT r=actions[k];
        if((k==2&&g_show_hidden)||(k==4&&g_preview_open)) fm_draw_box(mem,r,fsc(6),wb.selection,wb.selection_rail);
        wb_symbol(mem,icons,(RECT){r.left,r.top,r.left+fsc(32),r.bottom},glyphs[k],k==0?wb.accent_text:wb.text);
        r.left+=fsc(34);
        DrawTextW(mem,labels[k],-1,&r,DT_LEFT|DT_SINGLELINE|DT_VCENTER);
    }

    // 3. Left Quick Access & Drives Sidebar
    int side_w = fsc(176);
    RECT sbg = { 0, fsc(128), side_w, H - fsc(26) };
    HBRUSH sbr = CreateSolidBrush(wb.bg); FillRect(mem, &sbg, sbr); DeleteObject(sbr);
    g_nav_hit_cnt = 0;
    int ny = fsc(138);
    for (int i = 0; i < g_nav_total && ny + fsc(34) < H - fsc(30); ++i) {
        if (!g_nav_paths[i][0]) ny += fsc(8);
        RECT nr = { fsc(8), ny, side_w - fsc(8), ny + fsc(32) };
        int act = (_stricmp(g_nav_paths[i], g_tabs[g_tab_cur].path) == 0);
        if (act) fm_draw_box(mem, nr, fsc(5), wb.selection, wb.selection_rail);
        WCHAR wl[64]; MultiByteToWideChar(CP_UTF8, 0, g_nav_labels[i], -1, wl, 63);
        if(nav_special[i]) {
            RECT ib={nr.left+fsc(9),nr.top+(fsc(32)-fsc(16))/2,nr.left+fsc(25),nr.top+(fsc(32)+fsc(16))/2};
            fm_draw_special_folder(mem,ib,nav_special[i]);
        } else {
            wb_symbol(mem,icons,(RECT){nr.left,nr.top,nr.left+fsc(34),nr.bottom},nav_icon[i],act?wb.accent_text:wb.muted);
        }
        RECT tr = { nr.left + fsc(38), nr.top, nr.right - fsc(6), nr.bottom };
        SelectObject(mem, g_fm_fn); SetTextColor(mem, act ? wb.text : wb.muted);
        DrawTextW(mem, wl, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        g_nav_hits[g_nav_hit_cnt++] = (FmHit){ nr, i };
        ny += fsc(35);
    }

    // 4. Virtualized File List (Paints ONLY visible rows!) + Optional Quick Preview Pane
    int show_pv = g_preview_open && W >= fsc(780);
    int pv_w = show_pv ? fsc(288) : 0;
    int xfer_h = fm_xfer_bar_visible() ? fsc(44) : 0;
    int lx0 = side_w + fsc(8), lx1 = W - fsc(10) - (show_pv ? (pv_w + fsc(8)) : 0);
    int ly0 = fsc(162), ly1 = H - fsc(28) - xfer_h;
    g_rc_list_area = (RECT){ lx0, ly0, lx1, ly1 };
    RECT hdr = { lx0, fsc(130), lx1, fsc(161) };
    wb_fill_vertical(mem,&hdr,0,wb.surface_top,wb.surface_bottom);
    SelectObject(mem, g_fm_fb); SetTextColor(mem, wb.muted);
    int list_w = lx1 - lx0;
    int detail = list_w >= fsc(660);
    int name_end=lx1-fsc(detail?390:220);
    headers[0]=(RECT){lx0,hdr.top,name_end,hdr.bottom};
    headers[2]=(RECT){name_end,hdr.top,lx1-fsc(220),hdr.bottom};
    headers[3]=(RECT){lx1-fsc(220),hdr.top,lx1-fsc(110),hdr.bottom};
    headers[1]=(RECT){lx1-fsc(110),hdr.top,lx1,hdr.bottom};
    const WCHAR *columns[]={L"Name",L"Size",L"Modified",L"Type"};
    for(int i=0;i<4;i++) {
        RECT r=headers[i];
        if(IsRectEmpty(&r)) continue;
        InflateRect(&r,-fsc(9),0);
        WCHAR label[32];
        swprintf(label,32,L"%ls%ls",columns[i],i!=g_sort_col?L"":g_sort_desc?L"  ↓":L"  ↑");
        SetTextColor(mem,i==g_sort_col?wb.accent_text:wb.muted);
        DrawTextW(mem,label,-1,&r,(i==1?DT_RIGHT:DT_LEFT)|DT_VCENTER|DT_SINGLELINE);
    }

    HRGN clip = CreateRectRgn(lx0, ly0, lx1, ly1);
    SelectClipRgn(mem, clip);
    int rh = fsc(31);
    int max_scroll=g_vis_cnt*rh-(ly1-ly0);
    if(max_scroll<0) max_scroll=0;
    if(g_tabs[g_tab_cur].scroll_y>max_scroll) g_tabs[g_tab_cur].scroll_y=max_scroll;
    int first = g_tabs[g_tab_cur].scroll_y / rh;
    if (first < 0) first = 0;
    for (int i = first; i < g_vis_cnt; ++i) {
        int y = ly0 + i * rh - g_tabs[g_tab_cur].scroll_y;
        if (y > ly1) break;
        const FmRow* r = &g_rows[g_vis[i]];
        RECT rr = { lx0, y, lx1, y + rh - 1 };
        int sel = picked[g_vis[i]];
        if (sel) {
            HBRUSH sb = CreateSolidBrush(wb.selection); FillRect(mem, &rr, sb); DeleteObject(sb);
        } else if (i & 1) {
            HBRUSH ab = CreateSolidBrush(wb.bg); FillRect(mem, &rr, ab); DeleteObject(ab);
        }
        int icon=fsc(16);
        RECT icon_box={lx0+fsc(8),y+(rh-icon)/2,lx0+fsc(8)+icon,y+(rh-icon)/2+icon};
        if(r->special) fm_draw_special_folder(mem,icon_box,r->special);
        else DrawIconEx(mem,icon_box.left,icon_box.top,r->is_dir?folder_icon:file_icon,icon,icon,0,NULL,DI_NORMAL);
        WCHAR wd[280]={0}; MultiByteToWideChar(CP_UTF8,0,r->name,-1,wd,280);
        RECT cn = { lx0 + fsc(32), y, name_end-fsc(8), y + rh };
        SelectObject(mem,g_fm_fn);
        SetTextColor(mem,wb.text);
        if(sel) {
            RECT rail={lx0,y+fsc(5),lx0+fsc(3),y+rh-fsc(5)};
            SetDCBrushColor(mem,wb.selection_rail);
            FillRect(mem,&rail,GetStockObject(DC_BRUSH));
        }
        DrawTextW(mem, wd, -1, &cn, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

        const char* type_txt = r->is_dir ? "Folder" : (r->ext[0] ? r->ext : "File");
        char arch_type[32];
        if (tab->is_archive && !r->is_dir) {
            const char* m = r->arch_method == 93 ? "ZSTD" : (r->arch_method == 8 ? "DEFL" : (r->arch_method == 0 && !strcmp(tab->archive_fmt, "zip64") ? "STORE" : tab->archive_fmt));
            snprintf(arch_type, sizeof(arch_type), "%s [%s]", r->ext[0] ? r->ext : "file", m);
            type_txt = arch_type;
        }
        WCHAR wt[32]; MultiByteToWideChar(CP_UTF8, 0, type_txt, -1, wt, 31);
        RECT ct = { lx1 - fsc(215), y, lx1 - fsc(115), y + rh };
        SelectObject(mem, g_fm_fs); SetTextColor(mem, wb.muted);
        DrawTextW(mem, wt, -1, &ct, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        if(detail && r->mtime_unix) {
            ULARGE_INTEGER ticks;
            ticks.QuadPart=(r->mtime_unix+11644473600ULL)*10000000ULL;
            FILETIME ft={ticks.LowPart,ticks.HighPart};
            SYSTEMTIME utc,local;
            if(FileTimeToSystemTime(&ft,&utc)&&SystemTimeToTzSpecificLocalTime(NULL,&utc,&local)) {
                WCHAR stamp[32];
                swprintf(stamp,32,L"%04u-%02u-%02u   %02u:%02u",local.wYear,local.wMonth,local.wDay,local.wHour,local.wMinute);
                RECT date={name_end+fsc(9),y,lx1-fsc(224),y+rh};
                DrawTextW(mem,stamp,-1,&date,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS);
            }
        }
        if (!r->is_dir || r->size_known) {
            char szs[32]; fm_fmt_sz(r->size_bytes, szs, sizeof(szs));
            WCHAR ws[32]; MultiByteToWideChar(CP_UTF8, 0, szs, -1, ws, 31);
            RECT cs = { lx1 - fsc(110), y, lx1 - fsc(10), y + rh };
            DrawTextW(mem, ws, -1, &cs, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
    }
    SelectClipRgn(mem, NULL); DeleteObject(clip);

    if (show_pv) {
        RECT pv_rc = { lx1 + fsc(8), fsc(130), W - fsc(10), ly1 };
        fm_paint_preview_pane(mem, pv_rc);
    } else {
        SetRectEmpty(&g_rc_preview_pane);
    }
    fm_paint_xfer_bar(mem, W, H);

    // 5. Status Bar
    RECT ft = { fsc(10), H - fsc(24), W - fsc(10), H - fsc(2) };
    DeleteObject(icons);
    char fl[320]; snprintf(fl,sizeof(fl),"%s",g_status);
    if(!g_vis_cnt) { SetTextColor(mem,wb.muted); SelectObject(mem,g_fm_fn);
        DrawTextW(mem,g_find_lo[0]?L"No matching items":L"No items to show",-1,&g_rc_list_area,DT_SINGLELINE|DT_CENTER|DT_VCENTER); }
    if(g_find_lo[0]&&!address_mode) snprintf(fl,sizeof(fl),"%d of %d items",g_vis_cnt,g_row_cnt);
    if(pick_count>1&&!address_mode&&!strncmp(g_status,"Could not",9)) snprintf(fl,sizeof(fl),"%s",g_status);
    else if(pick_count>1&&!address_mode) snprintf(fl,sizeof(fl),"%d selected of %d items",pick_count,g_vis_cnt);
    WCHAR wf[320]; MultiByteToWideChar(CP_UTF8, 0, fl, -1, wf, 319);
    SelectObject(mem, g_fm_fs); SetTextColor(mem, wb.muted);
    DrawTextW(mem, wf, -1, &ft, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    wb_finish_frame(hwnd,hdc,mem,W,H);
    EndPaint(hwnd, &ps);
}

static void fm_layout(HWND hwnd) {
    RECT rc; GetClientRect(hwnd, &rc);
    int W = rc.right - rc.left;
    if(g_fm_addr) MoveWindow(g_fm_addr,fsc(184),fsc(55),W-fsc(432),fsc(20),TRUE);
    if(g_fm_find) MoveWindow(g_fm_find,W-fsc(192),fsc(55),fsc(172),fsc(20),TRUE);
}

static void fm_open_selected(void) {
    if (g_vis_cnt <= 0 || g_tabs[g_tab_cur].sel_idx < 0 || g_tabs[g_tab_cur].sel_idx >= g_vis_cnt) return;
    const FmTab* tab = &g_tabs[g_tab_cur];
    const FmRow* r = &g_rows[g_vis[tab->sel_idx]];
    if (tab->is_archive) {
        if (r->is_dir) {
            char next[4640];
            char sub[512]; snprintf(sub, sizeof(sub), "%s", r->arch_full);
            size_t sl = strlen(sub);
            if (sl > 0 && sub[sl - 1] == '/') sub[sl - 1] = '\0';
            snprintf(next, sizeof(next), "%s!%s", tab->archive_path, sub);
            fm_load_dir(next);
        } else {
            g_preview_open = 1;
            fm_preview_request_current();
            InvalidateRect(g_fm_hwnd, NULL, FALSE);
        }
        return;
    }
    char full[4878];
    size_t pl = strlen(tab->path);
    snprintf(full, sizeof(full), "%s%s%s", tab->path, (pl && tab->path[pl - 1] == '\\') ? "" : "\\", r->name);
    if (r->is_dir) {
        fm_load_dir(full);
    } else if (fm_is_browsable_archive(r->ext)) {
        char vpath[4900];
        snprintf(vpath, sizeof(vpath), "%s!", full);
        fm_load_dir(vpath);
    } else {
        WCHAR wf[1400];
        if(!utf8_to_wide_ext(full,wf,1400)||(INT_PTR)ShellExecuteW(NULL,L"open",wf,NULL,NULL,SW_SHOWNORMAL)<=32)
            strcpy(g_status,"Could not open this file.");
    }
}

static void fm_go_up(void) {
    FmTab* tab = &g_tabs[g_tab_cur];
    if (tab->is_archive) {
        if (tab->archive_subdir[0]) {
            char sub[512]; snprintf(sub, sizeof(sub), "%s", tab->archive_subdir);
            size_t sl = strlen(sub);
            while (sl > 0 && sub[sl - 1] == '/') sub[--sl] = '\0';
            char* slash = strrchr(sub, '/');
            if (slash) *slash = '\0'; else sub[0] = '\0';
            char next[4640]; snprintf(next, sizeof(next), "%s!%s", tab->archive_path, sub);
            fm_load_dir(next);
        } else {
            char p[4096]; snprintf(p, sizeof(p), "%s", tab->archive_path);
            char* sl = strrchr(p, '\\');
            if (sl) {
                if (sl == p + 2 && p[1] == ':') sl[1] = '\0';
                else *sl = '\0';
                fm_load_dir(p);
            }
        }
        return;
    }
    char p[4096]; snprintf(p, sizeof(p), "%s", tab->path);
    size_t L = strlen(p); while (L > 3 && p[L - 1] == '\\') p[--L] = '\0';
    if (p[0] == '\\' && p[1] == '\\') {
        // UNC path \\server\share\sub -> do not climb above \\server\share
        char* s1 = strchr(p + 2, '\\');
        char* s2 = s1 ? strchr(s1 + 1, '\\') : NULL;
        if (!s2) return;
        char* last = strrchr(p, '\\');
        if (last && last > s2) *last = '\0';
        else *s2 = '\0';
        fm_load_dir(p);
        return;
    }
    char* sl = strrchr(p, '\\');
    if (!sl) return;
    if (sl == p + 2 && p[1] == ':') sl[1] = '\0';
    else *sl = '\0';
    fm_load_dir(p);
}

// Native pure-Blood Archive Create / Extract helpers (no separate app required!)
static void fm_create_archive_selected(const char* method) {
    if (!pick_count || g_tabs[g_tab_cur].is_archive) return;
    const char* base = g_tabs[g_tab_cur].path;
    size_t bl = strlen(base);
    const char* stem = (pick_count == 1) ? g_rows[g_vis[g_tabs[g_tab_cur].sel_idx]].name : "Archive";
    char out_zip[4400];
    snprintf(out_zip, sizeof(out_zip), "%s%s%s.zip", base, (bl && base[bl - 1] == '\\') ? "" : "\\", stem);
    WCHAR wout[1400] = L"";
    MultiByteToWideChar(CP_UTF8, 0, out_zip, -1, wout, 1399);
    // Avoid clobbering existing archive: generate unique suffix if needed
    WCHAR wuniq[1400];
    if (xfer_unique_dest(wout, wuniq, ARRAYSIZE(wuniq))) wcscpy(wout, wuniq);

    size_t cap = 4096 + (size_t)pick_count * 1200;
    WCHAR* cmd = (WCHAR*)malloc(cap * sizeof(WCHAR));
    if (!cmd) return;
    WCHAR wmeth[32] = L"zstd";
    MultiByteToWideChar(CP_UTF8, 0, method, -1, wmeth, 31);
    size_t pos = (size_t)_snwprintf(cmd, cap - 1, L"archive-create \"%ls\" --method %ls", wout, wmeth);
    for (int i = 0; i < g_vis_cnt; ++i) {
        if (!picked[g_vis[i]]) continue;
        char full[4400];
        snprintf(full, sizeof(full), "%s%s%s", base, (bl && base[bl - 1] == '\\') ? "" : "\\", g_rows[g_vis[i]].name);
        WCHAR wf[1200] = L"";
        MultiByteToWideChar(CP_UTF8, 0, full, -1, wf, 1199);
        if (pos + wcslen(wf) + 8 < cap) pos += (size_t)_snwprintf(cmd + pos, cap - pos - 1, L" \"%ls\"", wf);
    }
    cmd[cap - 1] = L'\0';
    char bmsg[160], okm[180];
    snprintf(bmsg, sizeof(bmsg), "Creating ZIP64 (%s) archive in background...", method);
    snprintf(okm, sizeof(okm), "Archive created (%s).", method);
    fm_launch_async_cli(1, cmd, bmsg, okm, "Could not create archive. Check permissions or symlinks.");
    free(cmd);
}

static void fm_extract_archive_action(const char* arch_path, int here, const char* member_filter) {
    char dest[4400];
    snprintf(dest, sizeof(dest), "%s", arch_path);
    if (here) {
        char* sl = strrchr(dest, '\\');
        if (sl) { if (sl == dest + 2 && dest[1] == ':') sl[1] = '\0'; else *sl = '\0'; }
    } else {
        char* dot = strrchr(dest, '.');
        char* sl = strrchr(dest, '\\');
        if (dot && (!sl || dot > sl)) *dot = '\0';
        else strncat(dest, "_extracted", sizeof(dest) - strlen(dest) - 1);
    }
    WCHAR warch[1200] = L"", wdst[1200] = L"", wmem[512] = L"", cmd[3200] = L"";
    MultiByteToWideChar(CP_UTF8, 0, arch_path, -1, warch, 1199);
    MultiByteToWideChar(CP_UTF8, 0, dest, -1, wdst, 1199);
    if (member_filter && member_filter[0]) {
        MultiByteToWideChar(CP_UTF8, 0, member_filter, -1, wmem, 511);
        _snwprintf(cmd, ARRAYSIZE(cmd) - 1, L"archive-extract \"%ls\" \"%ls\" --member \"%ls\"", warch, wdst, wmem);
    } else {
        _snwprintf(cmd, ARRAYSIZE(cmd) - 1, L"archive-extract \"%ls\" \"%ls\"", warch, wdst);
    }
    cmd[ARRAYSIZE(cmd) - 1] = L'\0';
    fm_launch_async_cli(2, cmd, "Extracting archive safely in background...",
        "Archive extracted safely.", "Extraction failed (corrupt, unsafe path, or encrypted archive).");
}

// Delegate clipboard formats, collision prompts and Properties to the shell.
static void fm_verb(const char *verb) {
    int paste=!strcmp(verb,"paste");
    IContextMenu *menu=NULL;
    HRESULT result;
    if(!paste) {
        if(!pick_count) return;
        result=fm_group(&IID_IContextMenu,(void**)&menu);
    } else {
        WCHAR path[1400];
        if(!utf8_to_wide_ext(g_tabs[g_tab_cur].path,path,1400)) return;
        IShellItem *item=NULL;
        result=SHCreateItemFromParsingName(path,NULL,&IID_IShellItem,(void**)&item);
        if(SUCCEEDED(result)) {
            result=item->lpVtbl->BindToHandler(item,NULL,&BHID_SFUIObject,&IID_IContextMenu,(void**)&menu);
            item->lpVtbl->Release(item);
        }
    }
    if(SUCCEEDED(result)) {
        CMINVOKECOMMANDINFO ci={sizeof(ci)};
        ci.hwnd=g_fm_hwnd;
        ci.fMask=CMIC_MASK_NOASYNC;
        ci.lpVerb=verb;
        ci.nShow=SW_SHOWNORMAL;
        result=menu->lpVtbl->InvokeCommand(menu,&ci);
        menu->lpVtbl->Release(menu);
    }
    if(FAILED(result)) {
        snprintf(g_status,sizeof(g_status),"Could not %s (0x%08lX).",verb,(unsigned long)result);
        InvalidateRect(g_fm_hwnd,NULL,FALSE);
    } else if(paste) { trim_history(cursor); fm_load_dir(g_tabs[g_tab_cur].path); }
}

static void fm_address(int create) {
    address_mode=create;
    if(create==RENAME_ITEM) {
        if(!fm_item_path(rename_source,1400)) { address_mode=ADDRESS; return; }
        SetWindowTextW(g_fm_addr,wcsrchr(rename_source,L'\\')+1);
        strcpy(g_status,"Enter a new name above. Esc cancels.");
    } else if(create) {
        SetWindowTextW(g_fm_addr,L"New folder");
        strcpy(g_status,"Name the new folder above. Enter creates it here. Esc cancels.");
    }
    SetFocus(g_fm_addr);
    SendMessageW(g_fm_addr,EM_SETSEL,0,-1);
    InvalidateRect(g_fm_hwnd,NULL,FALSE);
}

static void fm_submit(void) {
    WCHAR value[1024]={0}, path[1060]={0};
    char dir[4096]={0};
    GetWindowTextW(g_fm_addr,value,1024);
    if(address_mode) {
        size_t len=wcslen(value);
        if(!len||wcspbrk(value,L"\\/:*?\"<>|")||value[len-1]==L'.'||value[len-1]==L' ') goto invalid;
        if(!utf8_to_wide_ext(g_tabs[g_tab_cur].path,path,1060)) goto invalid;
        if(wcslen(path)+len+2>=1060) goto invalid;
        if(path[wcslen(path)-1]!=L'\\') wcscat(path,L"\\");
        wcscat(path,value);
        if(!wb_extend(path,1060)) goto invalid;
        int rename=address_mode==RENAME_ITEM;
        if(!(rename?record_rename(rename_source,path):CreateDirectoryW(path,NULL))) {
            snprintf(g_status,sizeof(g_status),"Cannot %s (Windows error %lu). Check the name and permissions.",rename?"rename item":"create folder",GetLastError());
            goto retry;
        }
        fm_load_dir(g_tabs[g_tab_cur].path);
        if(!rename) trim_history(cursor);
        strcpy(g_status,rename?"Item renamed.":"Folder created.");
    } else {
        char raw_u8[4096] = "";
        WideCharToMultiByte(CP_UTF8, 0, value, -1, raw_u8, sizeof(raw_u8) - 1, NULL, NULL);
        if (strchr(raw_u8, '!')) { fm_load_dir(raw_u8); SetFocus(g_fm_hwnd); return; }
        DWORD n=GetFullPathNameW(value,1060,path,NULL);
        if(!n||n>=1024||!WideCharToMultiByte(CP_UTF8,0,path,-1,dir,sizeof(dir),NULL,NULL)) goto invalid;
        utf8_to_wide_ext(dir,path,1060);
        DWORD attr=GetFileAttributesW(path);
        if(attr==INVALID_FILE_ATTRIBUTES) goto invalid;
        if(!(attr&FILE_ATTRIBUTE_DIRECTORY)) {
            const char* dot = strrchr(dir, '.');
            if (dot && fm_is_browsable_archive(dot + 1)) {
                char vp[4200]; snprintf(vp, sizeof(vp), "%s!", dir);
                fm_load_dir(vp);
                SetFocus(g_fm_hwnd);
                return;
            }
            goto invalid;
        }
        fm_load_dir(dir);
    }
    SetFocus(g_fm_hwnd);
    return;
invalid:
    strcpy(g_status,address_mode?"Enter one valid name.":"Folder unavailable. Check the path and try again.");
retry:
    InvalidateRect(g_fm_hwnd,NULL,FALSE);
    SendMessageW(g_fm_addr,EM_SETSEL,0,-1);
}

static WNDPROC edit_proc;
static LRESULT CALLBACK fm_edit(HWND h,UINT msg,WPARAM w,LPARAM l) {
    if(msg==WM_KEYDOWN) {
        if(w==VK_RETURN) {
            if(h==g_fm_addr) fm_submit(); else SetFocus(g_fm_hwnd);
            return 0;
        }
        if(w==VK_ESCAPE) {
            if(h==g_fm_addr) fm_load_dir(g_tabs[g_tab_cur].path); else SetWindowTextW(h,L"");
            SetFocus(g_fm_hwnd);
            return 0;
        }
        if(w==VK_TAB) {
            SetFocus(h==g_fm_addr?g_fm_find:g_fm_hwnd);
            return 0;
        }
    }
    if(msg==WM_CHAR&&(w==VK_RETURN||w==VK_ESCAPE||w==VK_TAB)) return 0;
    return CallWindowProcW(edit_proc,h,msg,w,l);
}

static void fm_fonts(void) {
    HFONT old[]={g_fm_fb,g_fm_fn,g_fm_fs};
    g_fm_fb  = CreateFontW(-fsc(14), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_fm_fn  = CreateFontW(-fsc(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_fm_fs  = CreateFontW(-fsc(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SendMessageW(g_fm_addr,WM_SETFONT,(WPARAM)g_fm_fs,TRUE);
    SendMessageW(g_fm_find,WM_SETFONT,(WPARAM)g_fm_fs,TRUE);
    for(int i=0;i<3;i++) if(old[i]) DeleteObject(old[i]);
}

static void fm_new_tab(int duplicate) {
    if(g_tab_cnt>=MAX_FM_TABS) return;
    const char *path=g_tabs[g_tab_cur].path;
    if(!duplicate && g_nav_total && !strcmp(g_nav_labels[0],"Home")) path=g_nav_paths[0];
    g_tab_cur=g_tab_cnt++;
    ZeroMemory(&g_tabs[g_tab_cur],sizeof(FmTab));
    fm_load_dir(path);
}

static void fm_close_tab(int index) {
    if(g_tab_cnt<=1) return;
    if(g_closed_cnt==8) {
        memmove(g_closed_tabs,g_closed_tabs+1,7*sizeof(g_closed_tabs[0]));
        g_closed_cnt--;
    }
    strcpy(g_closed_tabs[g_closed_cnt++],g_tabs[index].path);
    for(int k=index;k+1<g_tab_cnt;k++) g_tabs[k]=g_tabs[k+1];
    g_tab_cnt--;
    if(g_tab_cur>index||g_tab_cur>=g_tab_cnt) g_tab_cur--;
    fm_load_dir(g_tabs[g_tab_cur].path);
}

static void fm_active_fs_dir(char* out, size_t cap) {
    const FmTab* t = &g_tabs[g_tab_cur];
    if (!t->is_archive) { snprintf(out, cap, "%s", t->path); return; }
    snprintf(out, cap, "%s", t->archive_path);
    char* sl = strrchr(out, '\\');
    if (sl) { if (sl == out + 2 && out[1] == ':') sl[1] = '\0'; else *sl = '\0'; }
}

static void fm_disk_usage(HWND hwnd) {
    WCHAR exe[MAX_PATH],args[1030],path[1024];
    char fsdir[4096]; fm_active_fs_dir(fsdir, sizeof(fsdir));
    DWORD n=GetModuleFileNameW(NULL,exe,MAX_PATH);
    if(!n||n>=MAX_PATH) return;
    WCHAR *base=wcsrchr(exe,L'\\');
    if(!base||wcscpy_s(base+1,MAX_PATH-(base+1-exe),L"wb-disk.exe")) return;
    if(!MultiByteToWideChar(CP_UTF8,0,fsdir,-1,path,1024)) return;
    // Double the trailing backslash before the closing quote for drive roots.
    swprintf(args,1030,L"\"%ls%ls\"",path,path[wcslen(path)-1]==L'\\'?L"\\":L"");
    if((INT_PTR)ShellExecuteW(hwnd,L"open",exe,args,NULL,SW_SHOWNORMAL)<=32)
        MessageBoxW(hwnd,L"Could not launch Disk.",L"Files",MB_ICONWARNING);
}

static DWORD WINAPI archive_folder(void *unused) {
    WCHAR out[1410];
    char report[256];
    swprintf(out,1410,L"%ls.zip",archive_source);
    return pack_folder(archive_source,out,report,sizeof(report))>0;
}

static void start_archive(void) {
    if(archive_worker||!fm_item_path(archive_source,1400)) return;
    InterlockedExchange(&cancel_archive,0);
    archive_worker=CreateThread(NULL,0,archive_folder,NULL,0,NULL);
    if(archive_worker) SetTimer(g_fm_hwnd,27,150,NULL);
    strcpy(g_status,archive_worker?"Creating ZIP archive…":"Unable to start the archive worker.");
    InvalidateRect(g_fm_hwnd,NULL,FALSE);
}

static LRESULT CALLBACK fm_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if(busy&&(msg==WM_CLOSE||msg==WM_KEYDOWN||msg==WM_CONTEXTMENU||msg==WM_LBUTTONDOWN)) return 0;
    if(fm_popup&&(msg==WM_INITMENUPOPUP||msg==WM_MENUCHAR||msg==WM_MEASUREITEM||msg==WM_DRAWITEM)) {
        LRESULT result=0;
        if(fm_popup->lpVtbl->HandleMenuMsg2(fm_popup,msg,wp,lp,&result)==S_OK) return result;
    }
    switch (msg) {
        case WM_CLOSE:
            if(archive_worker) {
                close_after_archive=TRUE;
                InterlockedExchange(&cancel_archive,1);
                return 0;
            }
            if(InterlockedCompareExchange(&g_xfer.active,0,0)) {
                fm_xfer_cancel();
                if(g_xfer.worker) WaitForSingleObject(g_xfer.worker, 3000);
            }
            break;
        case WM_DEVICECHANGE:
            fm_init_nav();
            InvalidateRect(hwnd,NULL,FALSE);
            return 0;
        case WM_FM_PREVIEW_READY:
            fm_preview_apply((PreviewRes*)lp);
            return 0;
        case WM_FM_FSIZE_UPDATE: {
            FolderSizeUpdate* u = (FolderSizeUpdate*)lp;
            if(u) {
                if(u->gen == InterlockedCompareExchange(&g_fsize_gen,0,0) && u->row_idx >= 0 && u->row_idx < g_row_cnt) {
                    g_rows[u->row_idx].size_bytes = u->bytes;
                    g_rows[u->row_idx].size_known = 1;
                    if(u->done) strcpy(g_status,"Folder sizes updated.");
                    InvalidateRect(hwnd,NULL,FALSE);
                }
                free(u);
            }
            return 0;
        }
        case WM_FM_ASYNC_DONE: {
            FmAsyncCliRes* res = (FmAsyncCliRes*)lp;
            if(res) {
                if(res->kind == 3) {
                    strcpy(g_status, res->exit_code == 0 ? "Duplicate scan complete." : "Duplicate scan failed.");
                    InvalidateRect(hwnd,NULL,FALSE);
                    if(res->exit_code == 0) fm_show_duplicates_report(hwnd, res->output);
                } else {
                    if(!address_mode && !g_tabs[g_tab_cur].is_archive) fm_load_dir(g_tabs[g_tab_cur].path);
                    snprintf(g_status,sizeof(g_status),"%s",res->msg);
                    InvalidateRect(hwnd,NULL,FALSE);
                }
                free(res->output);
                free(res);
            }
            return 0;
        }
        case WM_TIMER:
            if(wp==27&&archive_worker&&WaitForSingleObject(archive_worker,0)==WAIT_OBJECT_0) {
                DWORD ok=0;
                KillTimer(hwnd,27);
                GetExitCodeThread(archive_worker,&ok);
                CloseHandle(archive_worker); archive_worker=NULL;
                if(close_after_archive) { DestroyWindow(hwnd); return 0; }
                if(!address_mode) fm_load_dir(g_tabs[g_tab_cur].path);
                strcpy(g_status,ok?"ZIP created beside the source folder.":"ZIP not created. Check for an existing archive, inaccessible files, links or ZIP64 sizes.");
                InvalidateRect(hwnd,NULL,FALSE);
            }
            if(wp==28) {
                if(!InterlockedCompareExchange(&g_xfer.active,0,0)) {
                    if(g_xfer.worker) {
                        WaitForSingleObject(g_xfer.worker, 100);
                        CloseHandle(g_xfer.worker); g_xfer.worker=NULL;
                        if(!address_mode && !g_tabs[g_tab_cur].is_archive) fm_load_dir(g_tabs[g_tab_cur].path);
                        EnterCriticalSection(&g_xfer.cs);
                        snprintf(g_status,sizeof(g_status),"%s",g_xfer.last_summary);
                        LeaveCriticalSection(&g_xfer.cs);
                    }
                    if(!fm_xfer_bar_visible()) KillTimer(hwnd,28);
                }
                InvalidateRect(hwnd,NULL,FALSE);
            }
            return 0;
        case WM_SETTINGCHANGE: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case 0x0320:
            if(wb_refresh_colors()) {
                wb_replace_brush(&g_fm_bg,wb.bg); wb_replace_brush(&g_fm_inp,wb.panel);
                RedrawWindow(hwnd,NULL,NULL,RDW_INVALIDATE|RDW_ALLCHILDREN);
            }
            break;
        case WM_GETMINMAXINFO:
            ((MINMAXINFO*)lp)->ptMinTrackSize=(POINT){fsc(720),fsc(380)};
            return 0;
        case WM_DPICHANGED: {
            g_fm_dpi=wb_move_dpi((RECT*)lp,HIWORD(wp),900,460);
            RECT *r=(RECT*)lp;
            fm_fonts();
            SetWindowPos(hwnd,NULL,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);
            fm_layout(hwnd);
            return 0;
        }
        case WM_CONTEXTMENU: {
            if((HWND)wp!=hwnd) break;
            POINT pt={(short)LOWORD(lp),(short)HIWORD(lp)};
            int valid=pick_count>0;
            if(lp==-1) { pt=(POINT){g_rc_list_area.left+32,g_rc_list_area.top+12}; ClientToScreen(hwnd,&pt); }
            else {
                POINT at=pt; ScreenToClient(hwnd,&at);
                int i=(at.y-g_rc_list_area.top+g_tabs[g_tab_cur].scroll_y)/fsc(31);
                valid=PtInRect(&g_rc_list_area,at)&&i>=0&&i<g_vis_cnt;
                if(valid&&!picked[g_vis[i]]) fm_select(i,0,0);
            }
            InvalidateRect(hwnd,NULL,FALSE);
            FmTab *cur_tab = &g_tabs[g_tab_cur];
            if(cur_tab->is_archive) {
                HMENU menu=CreatePopupMenu();
                if(valid&&pick_count==1) {
                    const FmRow *sr=&g_rows[g_vis[cur_tab->sel_idx]];
                    AppendMenuW(menu,MF_STRING,1,sr->is_dir?L"Open folder":L"Quick Preview\tSpace");
                    AppendMenuW(menu,MF_STRING,31,L"Extract selected to folder");
                    AppendMenuW(menu,MF_SEPARATOR,0,NULL);
                }
                AppendMenuW(menu,MF_STRING,32,L"Extract all to folder");
                AppendMenuW(menu,MF_STRING,33,L"Extract all here");
                AppendMenuW(menu,MF_SEPARATOR,0,NULL);
                AppendMenuW(menu,MF_STRING,34,L"Exit archive");
                int id=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,hwnd,NULL);
                DestroyMenu(menu);
                if(id==1) fm_open_selected();
                if(id==31&&valid) fm_extract_archive_action(cur_tab->archive_path, 0, g_rows[g_vis[cur_tab->sel_idx]].arch_full);
                if(id==32) fm_extract_archive_action(cur_tab->archive_path, 0, "");
                if(id==33) fm_extract_archive_action(cur_tab->archive_path, 1, "");
                if(id==34) { cur_tab->archive_subdir[0]='\0'; fm_go_up(); }
                return 0;
            }
            if(valid&&GetKeyState(VK_SHIFT)<0) { fm_more_actions(pt); return 0; }
            HMENU menu=CreatePopupMenu();
            if(valid&&pick_count==1) {
                const FmRow *sr=&g_rows[g_vis[cur_tab->sel_idx]];
                int is_arch = !sr->is_dir && fm_is_browsable_archive(sr->ext);
                AppendMenuW(menu,MF_STRING,1,is_arch?L"Browse archive":L"Open");
                if(!sr->is_dir) AppendMenuW(menu,MF_STRING,20,L"Open with...");
                if(is_arch) {
                    AppendMenuW(menu,MF_STRING,21,L"Extract all to folder");
                    AppendMenuW(menu,MF_STRING,22,L"Extract all here");
                }
                AppendMenuW(menu,MF_STRING,23,L"Quick Preview\tSpace");
                if(!sr->is_dir) {
                    const char *formats[]={"png","jpg","jpeg","bmp","gif","tiff","tif"};
                    for(int j=0;j<(int)ARRAYSIZE(formats);j++) if(!_stricmp(sr->ext,formats[j]))
                        AppendMenuW(menu,MF_STRING,11,L"Open in Photos");
                }
                AppendMenuW(menu,MF_STRING,5,L"Rename\tF2");
            }
            if(valid) {
                AppendMenuW(menu,MF_SEPARATOR,0,NULL);
                AppendMenuW(menu,MF_STRING|(g_cli_busy?MF_GRAYED:0),24,L"Compress to ZIP (Deflate)");
                AppendMenuW(menu,MF_STRING|(g_cli_busy?MF_GRAYED:0),25,L"Compress to ZIP64 (Zstd - Compact)");
                if(pick_count>=2) AppendMenuW(menu,MF_STRING,26,L"Bulk Rename...");
                AppendMenuW(menu,MF_SEPARATOR,0,NULL);
                AppendMenuW(menu,MF_STRING,6,L"Copy\tCtrl+C");
                AppendMenuW(menu,MF_STRING,7,L"Cut\tCtrl+X");
                AppendMenuW(menu,MF_STRING,13,L"Move to Recycle Bin\tDel");
                AppendMenuW(menu,MF_STRING,12,L"More Windows actions...");
                AppendMenuW(menu,MF_STRING,8,L"Properties\tAlt+Enter");
            }
            AppendMenuW(menu,MF_SEPARATOR,0,NULL);
            AppendMenuW(menu,MF_STRING|(cursor?0:MF_GRAYED),14,L"Undo\tCtrl+Z");
            AppendMenuW(menu,MF_STRING|(cursor<depth?0:MF_GRAYED),15,L"Redo\tCtrl+Y");
            AppendMenuW(menu,MF_STRING,9,L"Paste here\tCtrl+V");
            if(IsClipboardFormatAvailable(CF_HDROP))
                AppendMenuW(menu,MF_STRING,27,L"Paste with Progress (Pause / Resume / ETA)");
            AppendMenuW(menu,MF_SEPARATOR,0,NULL);
            AppendMenuW(menu,MF_STRING,2,L"New folder\tCtrl+Shift+N");
            AppendMenuW(menu,MF_STRING,28,L"Calculate folder sizes");
            AppendMenuW(menu,MF_STRING|(g_cli_busy?MF_GRAYED:0),29,L"Find exact duplicates (SHA-256)...");
            AppendMenuW(menu,MF_STRING,3,L"Refresh\tF5");
            AppendMenuW(menu,MF_STRING,4,L"Personalization");
            int id=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,hwnd,NULL);
            DestroyMenu(menu);
            if(id==1) fm_open_selected();
            if(id==2) fm_address(1);
            if(id==3) fm_load_dir(cur_tab->path);
            if(id==4) wb_personalize(hwnd);
            if(id==5) fm_address(RENAME_ITEM);
            if(id==6) fm_verb("copy");
            if(id==7) fm_verb("cut");
            if(id==8) fm_verb("properties");
            if(id==9) fm_verb("paste");
            if(id==10) start_archive();
            if(id==13) recycle_selection();
            if(id==14||id==15) history_action(id==15);
            if(id==12) fm_more_actions(pt);
            if(id==20) fm_open_with_selected(hwnd);
            if(id==21||id==22) {
                char afull[4400]; size_t pl=strlen(cur_tab->path);
                snprintf(afull,sizeof(afull),"%s%s%s",cur_tab->path,(pl&&cur_tab->path[pl-1]=='\\')?"":"\\",g_rows[g_vis[cur_tab->sel_idx]].name);
                fm_extract_archive_action(afull, id==22, "");
            }
            if(id==23) { g_preview_open=1; fm_preview_request_current(); InvalidateRect(hwnd,NULL,FALSE); }
            if(id==24) fm_create_archive_selected("deflate");
            if(id==25) fm_create_archive_selected("zstd");
            if(id==26) fm_show_bulk_rename_dialog(hwnd);
            if(id==27) fm_start_managed_paste(hwnd, cur_tab->path);
            if(id==28) fm_start_folder_sizes();
            if(id==29) {
                WCHAR wd[1200]=L"", cmd[1400]=L"";
                MultiByteToWideChar(CP_UTF8,0,cur_tab->path,-1,wd,1199);
                _snwprintf(cmd,ARRAYSIZE(cmd)-1,L"duplicates \"%ls\"",wd);
                fm_launch_async_cli(3, cmd, "Scanning folder for exact SHA-256 duplicates...",
                    "Duplicate scan complete.", "Duplicate scan failed.");
            }
            if(id==11) {
                WCHAR file[1400],exe[1024],args[1420];
                DWORD n=GetModuleFileNameW(NULL,exe,1024);
                if(n&&n<1024&&fm_item_path(file,1400)) {
                    swprintf(args,1420,L"photo \"%ls\"",file);
                    ShellExecuteW(hwnd,L"open",exe,args,NULL,SW_SHOWNORMAL);
                }
            }
            return 0;
        }
        case WM_SIZE: fm_layout(hwnd); InvalidateRect(hwnd, NULL, FALSE); return 0;
        case WM_CTLCOLOREDIT:
            SetTextColor((HDC)wp, wb.text); SetBkColor((HDC)wp, wb.panel);
            return (LRESULT)g_fm_inp;
        case WM_COMMAND:
            if(HIWORD(wp)==EN_SETFOCUS||HIWORD(wp)==EN_KILLFOCUS) InvalidateRect(hwnd,NULL,FALSE);
            if (LOWORD(wp) == FM_FIND_ID && HIWORD(wp) == EN_CHANGE) {
                WCHAR wb[128]; GetWindowTextW(g_fm_find, wb, 127);
                char u8[512]={0}; WideCharToMultiByte(CP_UTF8, 0, wb, -1, u8, 512, NULL, NULL);
                size_t i = 0; for (; u8[i] && i < 127; ++i) g_find_lo[i] = (char)tolower((unsigned char)u8[i]);
                g_find_lo[i] = '\0';
                fm_rebuild_vis(); InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            break;
        case WM_MOUSEWHEEL: {
            static int carry;
            int steps=wb_wheel_steps(&carry,wp);
            if(!steps) return 0;
            g_tabs[g_tab_cur].scroll_y -= steps*fsc(31);
            if (g_tabs[g_tab_cur].scroll_y < 0) g_tabs[g_tab_cur].scroll_y = 0;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        case WM_SYSKEYDOWN:
            if(wp==VK_RETURN) { fm_verb("properties"); return 0; }
            if(wp==VK_LEFT||wp==VK_RIGHT) { fm_step(wp==VK_LEFT?-1:1); return 0; }
            if(wp==VK_UP) { fm_go_up(); return 0; }
            break;
        case WM_KEYDOWN:
            if(wp==VK_SPACE) {
                g_preview_open=!g_preview_open;
                if(g_preview_open) fm_preview_request_current(); else fm_preview_clear();
                InvalidateRect(hwnd,NULL,FALSE);
                return 0;
            }
            if(wp==VK_DELETE) { if(!(lp&(1L<<30))&&!g_tabs[g_tab_cur].is_archive) recycle_selection(); return 0; }
            if(GetKeyState(VK_CONTROL)<0&&(wp=='Z'||wp=='Y')) {
                if(!(lp&(1L<<30))) history_action(wp=='Y'||GetKeyState(VK_SHIFT)<0);
                return 0;
            }
            if(wp==VK_F2&&pick_count==1) { fm_address(RENAME_ITEM); return 0; }
            if(GetKeyState(VK_CONTROL)<0) {
                if(wp=='A'&&g_vis_cnt) {
                    anchor=0; fm_select(g_vis_cnt-1,0,1);
                    InvalidateRect(hwnd,NULL,FALSE); return 0;
                }
                if(wp=='C') { fm_verb("copy"); return 0; }
                if(wp=='X') { fm_verb("cut"); return 0; }
                if(wp=='V') { fm_verb("paste"); return 0; }
                if(wp=='T'&&GetKeyState(VK_SHIFT)<0) {
                    if(g_closed_cnt&&g_tab_cnt<MAX_FM_TABS) {
                        g_tab_cur=g_tab_cnt++;
                        ZeroMemory(&g_tabs[g_tab_cur],sizeof(FmTab));
                        fm_load_dir(g_closed_tabs[--g_closed_cnt]);
                    }
                    return 0;
                }
                if(wp==VK_TAB) {
                    g_tab_cur=(g_tab_cur+(GetKeyState(VK_SHIFT)<0?g_tab_cnt-1:1))%g_tab_cnt;
                    fm_load_dir(g_tabs[g_tab_cur].path);
                    return 0;
                }
            }
            if(wp==VK_TAB) { fm_address(0); return 0; }
            if(wp=='N'&&GetKeyState(VK_CONTROL)<0&&GetKeyState(VK_SHIFT)<0) { fm_address(1); return 0; }
            if (wp == VK_RETURN) { if(pick_count==1) fm_open_selected(); return 0; }
            if (wp == VK_BACK) { fm_go_up(); return 0; }
            if (wp == VK_F5) { fm_load_dir(g_tabs[g_tab_cur].path); return 0; }
            if(wp==VK_UP || wp==VK_DOWN) {
                FmTab *t=&g_tabs[g_tab_cur];
                int i=t->sel_idx+(wp==VK_UP?-1:1);
                if(i<0||i>=g_vis_cnt) return 0;
                fm_select(i,0,GetKeyState(VK_SHIFT)<0);
                if(g_preview_open) fm_preview_request_current();
                int rh=fsc(31), visible=g_rc_list_area.bottom-g_rc_list_area.top;
                if(i*rh<t->scroll_y) t->scroll_y=i*rh;
                if((i+1)*rh>t->scroll_y+visible) t->scroll_y=(i+1)*rh-visible;
                InvalidateRect(hwnd,NULL,FALSE);
                return 0;
            }
            if ((GetKeyState(VK_CONTROL) & 0x8000) && wp == 'T' && g_tab_cnt < MAX_FM_TABS) {
                fm_new_tab(0); return 0;
            }
            if ((GetKeyState(VK_CONTROL) & 0x8000) && wp == 'W' && g_tab_cnt > 1) {
                fm_close_tab(g_tab_cur); return 0;
            }
            if ((GetKeyState(VK_CONTROL) & 0x8000) && wp == 'H') { g_show_hidden = !g_show_hidden; fm_rebuild_vis(); InvalidateRect(hwnd, NULL, FALSE); return 0; }
            if ((GetKeyState(VK_CONTROL) & 0x8000) && wp == 'F' && g_fm_find) { SetFocus(g_fm_find); return 0; }
            if ((GetKeyState(VK_CONTROL) & 0x8000) && wp == 'L' && g_fm_addr) { fm_address(0); return 0; }
            break;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if (msg == WM_LBUTTONDOWN) {
                for (int i = 0; i < g_tab_hit_cnt; ++i) {
                    if (!PtInRect(&g_tab_hits[i].rc, pt)) continue;
                    if (g_tab_hits[i].id == 100) {
                        fm_new_tab((wp & MK_SHIFT)!=0);
                    } else if(g_tab_hits[i].id<g_tab_cnt) {
                        if(g_tab_cnt>1&&pt.x>g_tab_hits[i].rc.right-fsc(28)) {
                            fm_close_tab(i);
                            return 0;
                        } else g_tab_cur = g_tab_hits[i].id;
                        fm_load_dir(g_tabs[g_tab_cur].path);
                    }
                    return 0;
                }
                if(PtInRect(&g_rc_newdir,pt)) { if(!g_tabs[g_tab_cur].is_archive) fm_address(1); return 0; }
                SetFocus(hwnd);
                for(int i=0;i<4;i++) if(PtInRect(&headers[i],pt)) {
                    g_sort_desc=i==g_sort_col?!g_sort_desc:i==1||i==2;
                    g_sort_col=i;
                    fm_rebuild_vis();
                    InvalidateRect(hwnd,NULL,FALSE);
                    return 0;
                }
                if(PtInRect(&g_rc_preview_btn,pt)) {
                    g_preview_open=!g_preview_open;
                    if(g_preview_open) fm_preview_request_current(); else fm_preview_clear();
                    InvalidateRect(hwnd,NULL,FALSE);
                    return 0;
                }
                if(!IsRectEmpty(&g_xfer.rc_pause)&&PtInRect(&g_xfer.rc_pause,pt)) {
                    fm_xfer_toggle_pause(); InvalidateRect(hwnd,NULL,FALSE); return 0;
                }
                if(!IsRectEmpty(&g_xfer.rc_cancel)&&PtInRect(&g_xfer.rc_cancel,pt)) {
                    fm_xfer_cancel(); InvalidateRect(hwnd,NULL,FALSE); return 0;
                }
                if(!IsRectEmpty(&g_xfer.rc_col)&&PtInRect(&g_xfer.rc_col,pt)) {
                    fm_xfer_cycle_collision(); InvalidateRect(hwnd,NULL,FALSE); return 0;
                }
                if(PtInRect(&disk_rc,pt)) { fm_disk_usage(hwnd); return 0; }
                if(PtInRect(&back_rc,pt)) { fm_step(-1); return 0; }
                if(PtInRect(&forward_rc,pt)) { fm_step(1); return 0; }
                if(PtInRect(&refresh_rc,pt)) { fm_load_dir(g_tabs[g_tab_cur].path); return 0; }
                if(PtInRect(&hidden_rc,pt)) { g_show_hidden=!g_show_hidden; fm_rebuild_vis(); InvalidateRect(hwnd,NULL,FALSE); return 0; }
                if (PtInRect(&g_rc_up, pt)) { fm_go_up(); return 0; }
                if (PtInRect(&g_rc_term, pt)) {
                    char fsdir[4096]; fm_active_fs_dir(fsdir, sizeof(fsdir));
                    WCHAR wd[1024]; MultiByteToWideChar(CP_UTF8, 0, fsdir, -1, wd, 1023);
                    ShellExecuteW(NULL, L"open", L"wt.exe", L"-d .", wd, SW_SHOWNORMAL);
                    return 0;
                }
                for (int i = 0; i < g_nav_hit_cnt; ++i) {
                    if (PtInRect(&g_nav_hits[i].rc, pt)) {
                        const char *path=g_nav_paths[g_nav_hits[i].id];
                        if(*path) fm_load_dir(path);
                        else ShellExecuteW(hwnd,L"open",L"shell:RecycleBinFolder",NULL,NULL,SW_SHOWNORMAL);
                        return 0;
                    }
                }
            }
            if (PtInRect(&g_rc_list_area, pt)) {
                int rh = fsc(31);
                int idx = (pt.y - g_rc_list_area.top + g_tabs[g_tab_cur].scroll_y) / rh;
                if (idx >= 0 && idx < g_vis_cnt) {
                    int mods=wp&(MK_CONTROL|MK_SHIFT);
                    int defer=!mods&&picked[g_vis[idx]]&&pick_count>1;
                    if(!defer) fm_select(idx,wp&MK_CONTROL,wp&MK_SHIFT);
                    if(g_preview_open) fm_preview_request_current();
                    InvalidateRect(hwnd,NULL,FALSE);
                    if(msg==WM_LBUTTONDBLCLK) {
                        if(!mods) { fm_select(idx,0,0); fm_open_selected(); }
                    } else if(picked[g_vis[idx]]&&!g_tabs[g_tab_cur].is_archive) {
                        POINT screen=pt; ClientToScreen(hwnd,&screen);
                        if(DragDetect(hwnd,screen)) fm_drag();
                        else if(defer) { fm_select(idx,0,0); InvalidateRect(hwnd,NULL,FALSE); }
                    }
                } else {
                    fm_clear_selection(); InvalidateRect(hwnd,NULL,FALSE);
                }
            }
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: fm_paint(hwnd); return 0;
        case WM_DESTROY:
            InterlockedIncrement(&g_fsize_gen);
            fm_preview_clear();
            if(g_xfer.worker) { fm_xfer_cancel(); WaitForSingleObject(g_xfer.worker, 2000); CloseHandle(g_xfer.worker); g_xfer.worker=NULL; }
            xfer_free_jobs(g_xfer.jobs, g_xfer.job_cnt); g_xfer.jobs=NULL; g_xfer.job_cnt=0;
            trim_history(0);
            if(fm_registered) { RevokeDragDrop(hwnd); fm_registered=0; fm_leave(&fm_target.api); }
            wb_drop_frame(hwnd); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int32_t wb_files_ui_run(const uint8_t* init_u8, size_t ilen, uint8_t preview_mode) {
    (void)preview_mode;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    g_rows = (FmRow*)VirtualAlloc(NULL,MAX_FM_ROWS*sizeof(FmRow),MEM_RESERVE,PAGE_READWRITE);
    g_vis  = (int*)calloc(MAX_FM_ROWS, sizeof(int));
    if (!g_rows || !g_vis) return -1;

    HRESULT ole=OleInitialize(NULL);
    fm_init_nav();
    char init_dir[4096]; if(ilen>=sizeof(init_dir)) return -1; copy_u8_z(init_u8, ilen, init_dir, sizeof(init_dir));
    if (!init_dir[0]) snprintf(init_dir, sizeof(init_dir), "C:\\");
    g_tab_cnt = 1; g_tab_cur = 0;

    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc; memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.style = CS_DBLCLKS; wc.lpfnWndProc = fm_wnd_proc;
    wc.hInstance = hi; wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = L"WinBloodFilesClass";
    wb_class_icons(&wc);
    RegisterClassExW(&wc);

    g_fm_hwnd = CreateWindowExW(0, L"WinBloodFilesClass", L"Files",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1120, 720, NULL, NULL, hi, NULL);
    if (!g_fm_hwnd) return -1;
    g_fm_dpi=wb_fit_dpi(g_fm_hwnd,GetDpiForWindow(g_fm_hwnd),900,460,720);

    BOOL dark = wb.dark; DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(g_fm_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DwmSetWindowAttribute(g_fm_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    SHSTOCKICONINFO stock={sizeof(stock)};
    if(SUCCEEDED(SHGetStockIconInfo(SIID_FOLDER,SHGSI_ICON|SHGSI_SMALLICON,&stock))) folder_icon=stock.hIcon;
    if(SUCCEEDED(SHGetStockIconInfo(SIID_DOCNOASSOC,SHGSI_ICON|SHGSI_SMALLICON,&stock))) file_icon=stock.hIcon;
    g_fm_bg  = CreateSolidBrush(wb.bg);
    g_fm_inp = CreateSolidBrush(wb.panel);

    g_fm_addr = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 400, 22, g_fm_hwnd, (HMENU)(intptr_t)FM_ADDR_ID, hi, NULL);
    g_fm_find = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 180, 22, g_fm_hwnd, (HMENU)(intptr_t)FM_FIND_ID, hi, NULL);
    edit_proc=(WNDPROC)SetWindowLongPtrW(g_fm_addr,GWLP_WNDPROC,(LONG_PTR)fm_edit);
    SetWindowLongPtrW(g_fm_find,GWLP_WNDPROC,(LONG_PTR)fm_edit);
    SendMessageW(g_fm_addr,EM_SETLIMITTEXT,1023,0);
    SendMessageW(g_fm_find,EM_SETLIMITTEXT,126,0);
    fm_fonts();
    fm_layout(g_fm_hwnd);

    fm_load_dir(init_dir);
    if(SUCCEEDED(ole)) fm_registered=SUCCEEDED(RegisterDragDrop(g_fm_hwnd,&fm_target.api));
    ShowWindow(g_fm_hwnd, SW_SHOW);
    UpdateWindow(g_fm_hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }

    if(SUCCEEDED(ole)) OleUninitialize();
    if(folder_icon) DestroyIcon(folder_icon);
    if(file_icon) DestroyIcon(file_icon);
    VirtualFree(g_rows,0,MEM_RELEASE); free(g_vis);
    if (g_fm_fb) DeleteObject(g_fm_fb); if (g_fm_fn) DeleteObject(g_fm_fn); if (g_fm_fs) DeleteObject(g_fm_fs);
    if (g_fm_bg) DeleteObject(g_fm_bg); if (g_fm_inp) DeleteObject(g_fm_inp);
    return 0;
}
