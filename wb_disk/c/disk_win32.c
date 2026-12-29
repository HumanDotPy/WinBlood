#include "../../wb_native/c/path.h"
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
            if(L+wcslen(fd.cFileName)+2>=1079) continue;
            if (L > 0 && dir[L - 1] == L'\\') _snwprintf(sub, 1079, L"%ls%ls", dir, fd.cFileName);
            else _snwprintf(sub, 1079, L"%ls\\%ls", dir, fd.cFileName);
            sub[1079] = L'\0';
            if(wb_extend(sub,1080)) sum_subtree(sub, out_bytes, out_files, depth + 1);
        } else {
            *out_bytes += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            *out_files += 1;
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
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

typedef struct {
    char name[780], path[4878];
    uint64_t bytes, files;
    int is_dir;
    RECT rc;
} TmTile;

static RECT cleaner, parent_button, ranking[10];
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
    RECT hr={64,10,W-202,38};
    SelectObject(mem,g_df_b); SetTextColor(mem,wb.text);
    DrawTextW(mem,path,-1,&hr,DT_SINGLELINE|DT_PATH_ELLIPSIS|DT_NOPREFIX|DT_VCENTER);
    char size[32]; fmt_gb(g_tot_bytes,size,sizeof(size));
    WCHAR status[220];
    if(g_scanning) {
        unsigned long long folders=0, files=0, seen=0; char seen_s[32]="0 B";
        if(g_disk_job) {
            folders=(unsigned long long)InterlockedCompareExchange64((volatile LONG64*)&g_disk_job->folders_seen,0,0);
            files=(unsigned long long)InterlockedCompareExchange64((volatile LONG64*)&g_disk_job->files_seen,0,0);
            seen=(unsigned long long)InterlockedCompareExchange64((volatile LONG64*)&g_disk_job->bytes_seen,0,0);
            fmt_gb((uint64_t)seen,seen_s,sizeof(seen_s));
        }
        if(g_cancel_requested) swprintf(status,220,L"Cancelling…   %llu folders   ·   %llu files   ·   %hs seen",folders,files,seen_s);
        else swprintf(status,220,L"Scanning in background…   %llu folders   ·   %llu files   ·   %hs seen",folders,files,seen_s);
    } else if(g_scan_note[0]) wcscpy(status,g_scan_note);
    else swprintf(status,160,L"%hs   ·   %d items   ·   Scanned in %llu ms",size,child_count,g_scan_ms);
    RECT sub={64,39,W-196,62};
    SelectObject(mem,g_df_s); SetTextColor(mem,g_scanning?wb.accent_text:wb.muted);
    DrawTextW(mem,status,-1,&sub,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
    cleaner=(RECT){W-188,18,W-18,54};
    SetDCBrushColor(mem,g_scanning?wb.selection:wb.panel);
    FillRect(mem,&cleaner,GetStockObject(DC_BRUSH));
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
    }
    SetTextColor(mem,wb.accent_text);
    DrawTextW(mem,g_scanning?(g_cancel_requested?L"Cancelling…":L"Cancel scan"):L"Scan temporary files",-1,&cleaner,DT_SINGLELINE|DT_CENTER|DT_VCENTER);
    if(g_scanning) {
        DeleteObject(icons);
        RECT msg={64,118,W-64,H-70};
        SelectObject(mem,g_df_b); SetTextColor(mem,wb.text);
        DrawTextW(mem,L"Scanning this folder on a background thread…",-1,&msg,DT_SINGLELINE|DT_TOP|DT_CENTER);
        SelectObject(mem,g_df_s); SetTextColor(mem,wb.muted);
        OffsetRect(&msg,0,30);
        DrawTextW(mem,L"You can keep using the window, cancel this scan, or go up while it runs.",-1,&msg,DT_SINGLELINE|DT_TOP|DT_CENTER);
        SetTextColor(mem,wb.muted);
        OffsetRect(&msg,0,24);
        DrawTextW(mem,L"F5 rescans   ·   Backspace goes up",-1,&msg,DT_SINGLELINE|DT_TOP|DT_CENTER);
        SetTextColor(mem,wb.muted);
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
    DrawTextW(mem,L"Largest 36 by size   ·   Open a folder to explore   ·   Backspace to go up   ·   F5 to refresh",-1,&help,DT_SINGLELINE|DT_END_ELLIPSIS);
    if(!g_tile_cnt) DrawTextW(mem,g_scan_note[0]?g_scan_note:L"No data available",-1,&rc,DT_SINGLELINE|DT_CENTER|DT_VCENTER);
    const COLORREF kPal[4] = {
        wb.selection,wb.panel,wb.surface,wb.panel
    };
    int rx=18,ry=76,rw=W-34-sidebar,rh=H-122;
    int lim = g_tile_cnt < 36 ? g_tile_cnt : 36;
    uint64_t rem=0;
    for(int i=0;i<lim;i++) rem+=g_tiles[i].bytes;
    for(int i=0;i<lim;i++) SetRectEmpty(&g_tiles[i].rc);
    // Keep every painted area on the same denominator as its percentage.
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

static LRESULT CALLBACK disk_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_GETMINMAXINFO: ((MINMAXINFO*)lp)->ptMinTrackSize=(POINT){600,350}; return 0;
        case WM_SIZE: InvalidateRect(hwnd,NULL,FALSE); return 0;
        case WM_MOUSEWHEEL: {
            static int carry;
            int steps=wb_wheel_steps(&carry,wp);
            if(!steps) return 0;
            ranking_start-=steps;
            InvalidateRect(hwnd,NULL,FALSE); return 0;
        }
        case WM_KEYDOWN:
            if(wp==VK_F5) { disk_begin_scan(hwnd,g_cur_root); return 0; }
            if(wp==VK_BACK) return SendMessageW(hwnd,WM_RBUTTONDOWN,0,0);
            if(wp=='C') { if(g_scanning) disk_cancel_scan(hwnd); else request_clean=1; return 0; }
            if(!g_tile_cnt) return 0;
            if(wp==VK_LEFT||wp==VK_UP) { if(selected_tile>0) selected_tile--; }
            if(wp==VK_RIGHT||wp==VK_DOWN) {
                if(selected_tile+1<g_tile_cnt&&selected_tile<35&&!IsRectEmpty(&g_tiles[selected_tile+1].rc)) selected_tile++;
            }
            if(wp==VK_RETURN&&g_tiles[selected_tile].is_dir) disk_begin_scan(hwnd,g_tiles[selected_tile].path);
            InvalidateRect(hwnd,NULL,FALSE);
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            if(PtInRect(&parent_button,pt)) return SendMessageW(hwnd,WM_RBUTTONDOWN,0,0);
            for(int i=0;i<10;i++) if(PtInRect(&ranking[i],pt)&&ranking_start+i>=0&&ranking_start+i<g_tile_cnt) {
                selected_tile=ranking_start+i;
                if(g_tiles[selected_tile].is_dir) disk_begin_scan(hwnd,g_tiles[selected_tile].path);
                InvalidateRect(hwnd,NULL,FALSE);
                return 0;
            }
            if(PtInRect(&cleaner,pt)) { if(g_scanning) disk_cancel_scan(hwnd); else request_clean=1; return 0; }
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

int32_t wb_disk_ui_run(const uint8_t* init_u8, size_t ilen, uint8_t preview_mode) {
    (void)preview_mode;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED);
    char init_d[4096] = "C:\\";
    if (init_u8 && ilen > 0) { if(ilen>=sizeof(init_d)) return -1; size_t n=ilen; memcpy(init_d, init_u8, n); init_d[n] = '\0'; }
    snprintf(g_cur_root,sizeof(g_cur_root),"%s",init_d);
    g_scanning=1; // paint a loading frame immediately if Windows paints during creation

    HINSTANCE hi = GetModuleHandleW(NULL);
    WNDCLASSEXW wc; memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = disk_wnd_proc; wc.hInstance = hi;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)); wc.lpszClassName = L"WinBloodDiskClass";
    wb_class_icons(&wc);
    RegisterClassExW(&wc);

    HWND hw = CreateWindowExW(0, L"WinBloodDiskClass", L"Disk",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 1100, 680, NULL, NULL, hi, NULL);
    if (!hw) return -1;
    BOOL dark = wb.dark; DwmSetWindowAttribute(hw, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    g_df_b = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_df_s = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

    disk_window=hw;
    disk_begin_scan(hw,init_d);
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
    if(request_clean) return 2;
    if (g_df_b) DeleteObject(g_df_b); if (g_df_s) DeleteObject(g_df_s);
    return 0;
}
