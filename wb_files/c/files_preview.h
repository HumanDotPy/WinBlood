// WinBlood Files — Async Quick Preview Pane (Images/Video/PDF via IShellItemImageFactory,
// UTF-8 Text/Code Excerpts, Archive Member Previews) & Non-Blocking Folder Size Worker.
#ifndef WB_FILES_PREVIEW_H
#define WB_FILES_PREVIEW_H

#define WM_FM_PREVIEW_READY (WM_APP + 11)
#define WM_FM_FSIZE_UPDATE  (WM_APP + 12)

static int g_preview_open = 0;
static RECT g_rc_preview_btn;
static RECT g_rc_preview_pane;

static volatile LONG g_pv_gen = 0;
static HBITMAP g_pv_bmp = NULL;
static int g_pv_bmp_w = 0, g_pv_bmp_h = 0;
static char g_pv_title[280] = "";
static char g_pv_meta[256] = "";
static char g_pv_text[8192] = "";
static int g_pv_loading = 0;
static WCHAR g_pv_last_tmp[MAX_PATH] = L"";

typedef struct {
    LONG gen;
    int is_archive_member;
    char path[4096];        // OS file path OR archive path
    char member[1024];      // archive member full_path when is_archive_member
    char name[280];
    char ext[32];
    uint64_t size_bytes;
    uint64_t comp_size;
    int is_dir;
    int thumb_w;
    int thumb_h;
} PreviewReq;

typedef struct {
    LONG gen;
    HBITMAP hbmp;
    int bw, bh;
    char title[280];
    char meta[256];
    char text[8192];
    WCHAR temp_file[MAX_PATH];
} PreviewRes;

static int pv_is_visual_ext(const char* ext) {
    static const char* exts[] = {
        "png","jpg","jpeg","webp","bmp","gif","ico","tif","tiff","svg","heic","avif",
        "mp4","mkv","webm","mov","avi","wmv","m4v",
        "pdf"
    };
    for (int i = 0; i < (int)ARRAYSIZE(exts); ++i) {
        if (_stricmp(ext, exts[i]) == 0) return 1;
    }
    return 0;
}

static int pv_is_text_ext(const char* ext) {
    static const char* exts[] = {
        "txt","md","json","toml","yaml","yml","xml","ini","cfg","conf","log","csv","tsv",
        "blood","c","h","cpp","hpp","rs","py","js","ts","tsx","jsx","css","html","htm",
        "ps1","bat","cmd","sh","sql","gitignore","env","lock","makefile"
    };
    for (int i = 0; i < (int)ARRAYSIZE(exts); ++i) {
        if (_stricmp(ext, exts[i]) == 0) return 1;
    }
    return 0;
}

// Forward declaration implemented in files_dialogs.h
static int fm_run_self_cli(const WCHAR* args, char** out_buf, size_t* out_len, DWORD timeout_ms);

static void pv_read_text_excerpt(const WCHAR* wpath, char* out, size_t cap) {
    out[0] = '\0';
    HANDLE hf = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return;
    char raw[4096];
    DWORD got = 0;
    BOOL ok = ReadFile(hf, raw, sizeof(raw) - 1, &got, NULL);
    CloseHandle(hf);
    if (!ok || got == 0) return;
    raw[got] = '\0';
    // Reject binary files containing NUL bytes in first 2 KiB
    DWORD check = got < 2048 ? got : 2048;
    for (DWORD i = 0; i < check; ++i) {
        if (raw[i] == '\0') return;
    }
    size_t pos = 0;
    for (DWORD i = 0; i < got && pos + 2 < cap; ++i) {
        unsigned char c = (unsigned char)raw[i];
        if (c == '\r') continue;
        if (c == '\t') { out[pos++] = ' '; if (pos + 2 < cap) out[pos++] = ' '; }
        else if (c == '\n' || c >= 32) out[pos++] = (char)c;
    }
    out[pos] = '\0';
}

static DWORD WINAPI pv_worker_thr(LPVOID param) {
    PreviewReq* req = (PreviewReq*)param;
    if (!req) return 0;
    HRESULT hr_com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    PreviewRes* res = (PreviewRes*)calloc(1, sizeof(PreviewRes));
    if (!res) { free(req); if (SUCCEEDED(hr_com)) CoUninitialize(); return 0; }
    res->gen = req->gen;
    snprintf(res->title, sizeof(res->title), "%s", req->name);

    char szs[32]; fm_fmt_sz(req->size_bytes, szs, sizeof(szs));
    if (req->is_dir) {
        snprintf(res->meta, sizeof(res->meta), "%sFolder%s%s",
            req->is_archive_member ? "Archive " : "",
            req->size_bytes ? "  ·  " : "", req->size_bytes ? szs : "");
    } else if (req->is_archive_member) {
        char csz[32]; fm_fmt_sz(req->comp_size, csz, sizeof(csz));
        snprintf(res->meta, sizeof(res->meta), "Archive member  ·  %s (%s packed)", szs, csz);
    } else {
        snprintf(res->meta, sizeof(res->meta), "%s  ·  %s", req->ext[0] ? req->ext : "File", szs);
    }

    WCHAR target_w[1400] = L"";
    int have_file = 0;

    if (!req->is_dir) {
        if (req->is_archive_member) {
            if (req->size_bytes <= 16ULL * 1024ULL * 1024ULL) {
                WCHAR tdir[MAX_PATH] = L"";
                GetTempPathW(MAX_PATH, tdir);
                WCHAR extw[24] = L"";
                if (req->ext[0]) MultiByteToWideChar(CP_UTF8, 0, req->ext, -1, extw, 20);
                _snwprintf(res->temp_file, MAX_PATH - 1, L"%lswb_pv_%lu_%ld%ls%ls",
                    tdir, (unsigned long)GetCurrentProcessId(), (long)req->gen,
                    extw[0] ? L"." : L"", extw);
                WCHAR archw[1200] = L"", memw[1024] = L"", cmd[2800] = L"";
                MultiByteToWideChar(CP_UTF8, 0, req->path, -1, archw, 1199);
                MultiByteToWideChar(CP_UTF8, 0, req->member, -1, memw, 1023);
                _snwprintf(cmd, ARRAYSIZE(cmd) - 1, L"archive-preview \"%ls\" \"%ls\" \"%ls\"", archw, memw, res->temp_file);
                char* out = NULL; size_t olen = 0;
                if (fm_run_self_cli(cmd, &out, &olen, 8000) == 0 && GetFileAttributesW(res->temp_file) != INVALID_FILE_ATTRIBUTES) {
                    wcscpy(target_w, res->temp_file);
                    have_file = 1;
                } else {
                    snprintf(res->text, sizeof(res->text), "Preview unavailable for this archive member.");
                }
                free(out);
            } else {
                snprintf(res->text, sizeof(res->text), "Member is larger than 16 MiB.\nUse Extract selected to open it.");
            }
        } else {
            if (utf8_to_wide_ext(req->path, target_w, ARRAYSIZE(target_w))) have_file = 1;
        }
    }

    if (have_file && InterlockedCompareExchange(&g_pv_gen, 0, 0) == req->gen) {
        if (pv_is_visual_ext(req->ext)) {
            IShellItemImageFactory* factory = NULL;
            // Strip \\?\ prefix for IShellItemImageFactory when path < MAX_PATH
            const WCHAR* sh_path = target_w;
            if (!wcsncmp(sh_path, L"\\\\?\\", 4) && wcslen(sh_path + 4) < MAX_PATH && wcsncmp(sh_path + 4, L"UNC\\", 4) != 0)
                sh_path += 4;
            if (SUCCEEDED(SHCreateItemFromParsingName(sh_path, NULL, &IID_IShellItemImageFactory, (void**)&factory)) && factory) {
                SIZE want = { req->thumb_w > 64 ? req->thumb_w : 256, req->thumb_h > 64 ? req->thumb_h : 220 };
                HBITMAP hb = NULL;
                HRESULT hr = factory->lpVtbl->GetImage(factory, want, SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK, &hb);
                if (FAILED(hr)) hr = factory->lpVtbl->GetImage(factory, want, SIIGBF_RESIZETOFIT, &hb);
                if (SUCCEEDED(hr) && hb) {
                    BITMAP bm;
                    if (GetObjectW(hb, sizeof(bm), &bm)) {
                        res->hbmp = hb;
                        res->bw = bm.bmWidth;
                        res->bh = bm.bmHeight;
                    } else {
                        DeleteObject(hb);
                    }
                }
                factory->lpVtbl->Release(factory);
            }
        }
        if (!res->hbmp && (pv_is_text_ext(req->ext) || req->size_bytes <= 1048576ULL)) {
            pv_read_text_excerpt(target_w, res->text, sizeof(res->text));
        }
        if (!res->hbmp && !res->text[0]) {
            snprintf(res->text, sizeof(res->text), "Binary or unsupported preview format.\nDouble-click to open with default app.");
        }
    }

    if (SUCCEEDED(hr_com)) CoUninitialize();
    free(req);
    if (IsWindow(g_fm_hwnd) && PostMessageW(g_fm_hwnd, WM_FM_PREVIEW_READY, 0, (LPARAM)res)) {
        return 0;
    }
    if (res->hbmp) DeleteObject(res->hbmp);
    if (res->temp_file[0]) DeleteFileW(res->temp_file);
    free(res);
    return 0;
}

static void fm_preview_clear(void) {
    InterlockedIncrement(&g_pv_gen);
    if (g_pv_bmp) { DeleteObject(g_pv_bmp); g_pv_bmp = NULL; }
    g_pv_bmp_w = g_pv_bmp_h = 0;
    g_pv_title[0] = g_pv_meta[0] = g_pv_text[0] = '\0';
    g_pv_loading = 0;
    if (g_pv_last_tmp[0]) { DeleteFileW(g_pv_last_tmp); g_pv_last_tmp[0] = L'\0'; }
}

static void fm_preview_request_current(void) {
    if (!g_preview_open) return;
    if (g_vis_cnt <= 0 || g_tabs[g_tab_cur].sel_idx < 0 || g_tabs[g_tab_cur].sel_idx >= g_vis_cnt) {
        fm_preview_clear();
        return;
    }
    const FmTab* tab = &g_tabs[g_tab_cur];
    const FmRow* r = &g_rows[g_vis[tab->sel_idx]];
    LONG gen = InterlockedIncrement(&g_pv_gen);

    PreviewReq* req = (PreviewReq*)calloc(1, sizeof(PreviewReq));
    if (!req) return;
    req->gen = gen;
    req->is_archive_member = tab->is_archive;
    req->is_dir = r->is_dir;
    req->size_bytes = r->size_bytes;
    req->comp_size = r->comp_size;
    snprintf(req->name, sizeof(req->name), "%s", r->name);
    snprintf(req->ext, sizeof(req->ext), "%s", r->ext);
    if (tab->is_archive) {
        snprintf(req->path, sizeof(req->path), "%s", tab->archive_path);
        snprintf(req->member, sizeof(req->member), "%s", r->arch_full);
    } else {
        size_t pl = strlen(tab->path);
        snprintf(req->path, sizeof(req->path), "%s%s%s", tab->path,
                 (pl && tab->path[pl - 1] == '\\') ? "" : "\\", r->name);
    }
    req->thumb_w = fsc(268);
    req->thumb_h = fsc(240);
    g_pv_loading = 1;
    snprintf(g_pv_title, sizeof(g_pv_title), "%s", r->name);
    HANDLE ht = CreateThread(NULL, 0, pv_worker_thr, req, 0, NULL);
    if (ht) CloseHandle(ht);
    else { free(req); g_pv_loading = 0; }
}

static void fm_preview_apply(PreviewRes* res) {
    if (!res) return;
    if (res->gen != InterlockedCompareExchange(&g_pv_gen, 0, 0) || !g_preview_open) {
        if (res->hbmp) DeleteObject(res->hbmp);
        if (res->temp_file[0]) DeleteFileW(res->temp_file);
        free(res);
        return;
    }
    if (g_pv_bmp) { DeleteObject(g_pv_bmp); g_pv_bmp = NULL; }
    if (g_pv_last_tmp[0]) { DeleteFileW(g_pv_last_tmp); g_pv_last_tmp[0] = L'\0'; }
    g_pv_bmp = res->hbmp;
    g_pv_bmp_w = res->bw;
    g_pv_bmp_h = res->bh;
    snprintf(g_pv_title, sizeof(g_pv_title), "%s", res->title);
    snprintf(g_pv_meta, sizeof(g_pv_meta), "%s", res->meta);
    snprintf(g_pv_text, sizeof(g_pv_text), "%s", res->text);
    if (res->temp_file[0]) wcscpy(g_pv_last_tmp, res->temp_file);
    g_pv_loading = 0;
    free(res);
    if (g_fm_hwnd) InvalidateRect(g_fm_hwnd, NULL, FALSE);
}

static void fm_paint_preview_pane(HDC mem, RECT rc) {
    g_rc_preview_pane = rc;
    fm_draw_box(mem, rc, fsc(6), wb.panel, wb.border_subtle);
    int pad = fsc(12);
    RECT hdr = { rc.left + pad, rc.top + fsc(10), rc.right - pad, rc.top + fsc(32) };
    SelectObject(mem, g_fm_fb); SetTextColor(mem, wb.text);
    WCHAR wt[280] = {0};
    MultiByteToWideChar(CP_UTF8, 0, g_pv_title[0] ? g_pv_title : "Quick Preview", -1, wt, 279);
    DrawTextW(mem, wt, -1, &hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    RECT meta_rc = { rc.left + pad, hdr.bottom + fsc(2), rc.right - pad, hdr.bottom + fsc(20) };
    SelectObject(mem, g_fm_fs); SetTextColor(mem, wb.muted);
    WCHAR wm[256] = {0};
    MultiByteToWideChar(CP_UTF8, 0, g_pv_loading ? "Loading preview..." : g_pv_meta, -1, wm, 255);
    DrawTextW(mem, wm, -1, &meta_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    RECT body = { rc.left + pad, meta_rc.bottom + fsc(10), rc.right - pad, rc.bottom - pad };
    if (body.bottom <= body.top + fsc(20)) return;

    if (g_pv_bmp && g_pv_bmp_w > 0 && g_pv_bmp_h > 0) {
        int bw = body.right - body.left;
        int bh = body.bottom - body.top;
        double sx = (double)bw / (double)g_pv_bmp_w;
        double sy = (double)bh / (double)g_pv_bmp_h;
        double sc = sx < sy ? sx : sy;
        if (sc > 1.0) sc = 1.0;
        int dw = (int)(g_pv_bmp_w * sc), dh = (int)(g_pv_bmp_h * sc);
        if (dw < 1) dw = 1; if (dh < 1) dh = 1;
        int dx = body.left + (bw - dw) / 2;
        int dy = body.top + fsc(6);
        HDC bdc = CreateCompatibleDC(mem);
        if (bdc) {
            HGDIOBJ ob = SelectObject(bdc, g_pv_bmp);
            SetStretchBltMode(mem, HALFTONE);
            StretchBlt(mem, dx, dy, dw, dh, bdc, 0, 0, g_pv_bmp_w, g_pv_bmp_h, SRCCOPY);
            SelectObject(bdc, ob);
            DeleteDC(bdc);
        }
    } else if (g_pv_text[0]) {
        WCHAR wtxt[4096] = {0};
        MultiByteToWideChar(CP_UTF8, 0, g_pv_text, -1, wtxt, 4095);
        SelectObject(mem, g_fm_fs); SetTextColor(mem, wb.text);
        DrawTextW(mem, wtxt, -1, &body, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
    } else if (!g_pv_loading) {
        SelectObject(mem, g_fm_fs); SetTextColor(mem, wb.muted);
        DrawTextW(mem, L"Select a file (image, video, PDF, text, or archive member) to preview.", -1, &body, DT_LEFT | DT_TOP | DT_WORDBREAK);
    }
}

// ============================================================================
// Non-Blocking On-Demand Folder Size Worker
// ============================================================================

static volatile LONG g_fsize_gen = 0;

typedef struct {
    int row_idx;
    char full_path[4096];
} FolderSizeItem;

typedef struct {
    LONG gen;
    int count;
    FolderSizeItem* items;
} FolderSizeReq;

typedef struct {
    LONG gen;
    int row_idx;
    uint64_t bytes;
    int done;
} FolderSizeUpdate;

static uint64_t fsize_walk_dir(const WCHAR* wdir, LONG gen, int depth, int* visited) {
    if (depth > 20 || *visited > 250000 || InterlockedCompareExchange(&g_fsize_gen, 0, 0) != gen) return 0;
    WCHAR pat[1100];
    if (wcslen(wdir) > 1094) return 0;
    _snwprintf(pat, 1099, L"%ls\\*", wdir); pat[1099] = L'\0';
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    uint64_t total = 0;
    do {
        if (InterlockedCompareExchange(&g_fsize_gen, 0, 0) != gen) break;
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')))
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        (*visited)++;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (wcslen(wdir) + wcslen(fd.cFileName) + 2 < 1096) {
                WCHAR sub[1100];
                _snwprintf(sub, 1099, L"%ls\\%ls", wdir, fd.cFileName); sub[1099] = L'\0';
                total += fsize_walk_dir(sub, gen, depth + 1, visited);
            }
        } else {
            total += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        }
    } while (*visited <= 250000 && FindNextFileW(hf, &fd));
    FindClose(hf);
    return total;
}

static DWORD WINAPI fsize_worker_thr(LPVOID param) {
    FolderSizeReq* req = (FolderSizeReq*)param;
    if (!req) return 0;
    for (int i = 0; i < req->count; ++i) {
        if (InterlockedCompareExchange(&g_fsize_gen, 0, 0) != req->gen) break;
        WCHAR wd[1100];
        if (!utf8_to_wide_ext(req->items[i].full_path, wd, ARRAYSIZE(wd))) continue;
        int visited = 0;
        uint64_t sz = fsize_walk_dir(wd, req->gen, 0, &visited);
        if (InterlockedCompareExchange(&g_fsize_gen, 0, 0) != req->gen) break;
        FolderSizeUpdate* u = (FolderSizeUpdate*)calloc(1, sizeof(FolderSizeUpdate));
        if (u) {
            u->gen = req->gen;
            u->row_idx = req->items[i].row_idx;
            u->bytes = sz;
            u->done = (i + 1 == req->count);
            if (!IsWindow(g_fm_hwnd) || !PostMessageW(g_fm_hwnd, WM_FM_FSIZE_UPDATE, 0, (LPARAM)u)) free(u);
        }
    }
    free(req->items);
    free(req);
    return 0;
}

static void fm_start_folder_sizes(void) {
    if (g_tabs[g_tab_cur].is_archive) return;
    LONG gen = InterlockedIncrement(&g_fsize_gen);
    int dcnt = 0;
    for (int i = 0; i < g_row_cnt; ++i) if (g_rows[i].is_dir) dcnt++;
    if (dcnt == 0) {
        strcpy(g_status, "No subfolders to measure.");
        InvalidateRect(g_fm_hwnd, NULL, FALSE);
        return;
    }
    FolderSizeReq* req = (FolderSizeReq*)calloc(1, sizeof(FolderSizeReq));
    if (!req) return;
    req->gen = gen;
    req->items = (FolderSizeItem*)calloc((size_t)dcnt, sizeof(FolderSizeItem));
    if (!req->items) { free(req); return; }
    const char* base = g_tabs[g_tab_cur].path;
    size_t bl = strlen(base);
    int k = 0;
    for (int i = 0; i < g_row_cnt && k < dcnt; ++i) {
        if (!g_rows[i].is_dir) continue;
        req->items[k].row_idx = i;
        snprintf(req->items[k].full_path, sizeof(req->items[k].full_path), "%s%s%s",
                 base, (bl && base[bl - 1] == '\\') ? "" : "\\", g_rows[i].name);
        k++;
    }
    req->count = k;
    strcpy(g_status, "Calculating folder sizes in background...");
    InvalidateRect(g_fm_hwnd, NULL, FALSE);
    HANDLE ht = CreateThread(NULL, 0, fsize_worker_thr, req, 0, NULL);
    if (ht) CloseHandle(ht);
    else { free(req->items); free(req); }
}

#endif
