// WinBlood Files — Large Transfer Manager (Progress, MiB/s, ETA, Pause/Resume, Cancel,
// Explicit Collision Policies: Rename / Overwrite / Skip, Atomic `.wbpart` Interruption Recovery)
#ifndef WB_FILES_COPY_MGR_H
#define WB_FILES_COPY_MGR_H

enum {
    FM_COL_RENAME    = 0,
    FM_COL_OVERWRITE = 1,
    FM_COL_SKIP      = 2
};

typedef struct {
    WCHAR* src;
    WCHAR* dst;
    uint64_t size;
    int is_move;
} ManagedJob;

typedef struct {
    volatile LONG active;
    volatile LONG paused;
    volatile LONG cancel;
    volatile LONG collision_mode; // FM_COL_RENAME / FM_COL_OVERWRITE / FM_COL_SKIP
    volatile LONG files_total;
    volatile LONG files_done;
    volatile LONG files_skipped;
    volatile LONG files_failed;
    volatile LONGLONG bytes_total;
    volatile LONGLONG bytes_done;
    volatile LONGLONG cur_file_done;
    ULONGLONG start_tick;
    ULONGLONG paused_ms;
    ULONGLONG pause_started;
    HANDLE resume_evt;
    HANDLE worker;
    ManagedJob* jobs;
    int job_cnt;
    int job_cap;
    WCHAR cur_name[260];
    char last_summary[256];
    int just_finished;
    ULONGLONG finished_tick;
    CRITICAL_SECTION cs;
    int cs_init;
    RECT rc_bar;
    RECT rc_pause;
    RECT rc_cancel;
    RECT rc_col;
} ManagedTransfer;

static ManagedTransfer g_xfer;

static void xfer_init_once(void) {
    if (!g_xfer.cs_init) {
        InitializeCriticalSection(&g_xfer.cs);
        g_xfer.resume_evt = CreateEventW(NULL, TRUE, TRUE, NULL);
        g_xfer.cs_init = 1;
    }
}

static void xfer_free_jobs(ManagedJob* jobs, int cnt) {
    if (!jobs) return;
    for (int i = 0; i < cnt; ++i) {
        free(jobs[i].src);
        free(jobs[i].dst);
    }
    free(jobs);
}

static int xfer_push_job(ManagedJob** arr, int* cnt, int* cap, const WCHAR* s, const WCHAR* d, uint64_t sz, int is_move) {
    if (*cnt >= *cap) {
        int nc = (*cap) ? (*cap * 2) : 256;
        ManagedJob* na = (ManagedJob*)realloc(*arr, (size_t)nc * sizeof(ManagedJob));
        if (!na) return 0;
        *arr = na;
        *cap = nc;
    }
    (*arr)[*cnt].src = _wcsdup(s);
    (*arr)[*cnt].dst = _wcsdup(d);
    (*arr)[*cnt].size = sz;
    (*arr)[*cnt].is_move = is_move;
    if (!(*arr)[*cnt].src || !(*arr)[*cnt].dst) {
        free((*arr)[*cnt].src);
        free((*arr)[*cnt].dst);
        return 0;
    }
    (*cnt)++;
    return 1;
}

// Canonicalize a Windows path for containment checks:
// - Normalizes `/` -> `\`, resolves `.` / `..` via GetFullPathNameW
// - Resolves junctions, symlinks, SUBST drives and 8.3 names via GetFinalPathNameByHandleW
//   on the deepest existing ancestor, then re-attaches non-existent suffix segments
// - Strips `\\?\` (converting `\\?\UNC\` -> `\\`) and trailing `\` (except drive root `X:\`)
static void xfer_strip_ext_and_trailing(WCHAR* buf) {
    if (!wcsncmp(buf, L"\\\\?\\UNC\\", 8)) {
        memmove(buf + 2, buf + 8, (wcslen(buf + 8) + 1) * sizeof(WCHAR));
        buf[0] = L'\\'; buf[1] = L'\\';
    } else if (!wcsncmp(buf, L"\\\\?\\", 4)) {
        memmove(buf, buf + 4, (wcslen(buf + 4) + 1) * sizeof(WCHAR));
    }
    size_t len = wcslen(buf);
    while (len > 3 && buf[len - 1] == L'\\') {
        buf[--len] = L'\0';
    }
    // For UNC root or relative oddities, also trim trailing slash unless X:\
    if (len == 3 && buf[1] == L':' && buf[2] == L'\\') return;
    if (len > 1 && buf[len - 1] == L'\\' && !(len == 3 && buf[1] == L':')) {
        buf[--len] = L'\0';
    }
}

static int xfer_canonicalize_path(const WCHAR* raw, WCHAR* out, size_t cap) {
    if (!raw || !raw[0] || !out || cap < 16) return 0;
    WCHAR norm[2048];
    size_t rlen = wcslen(raw);
    if (rlen >= ARRAYSIZE(norm)) return 0;
    for (size_t i = 0; i <= rlen; ++i) norm[i] = (raw[i] == L'/') ? L'\\' : raw[i];
    // Strip \\?\ before GetFullPathNameW so relative segments resolve cleanly, then re-strip after
    WCHAR full[2048];
    const WCHAR* fp_in = norm;
    if (!wcsncmp(fp_in, L"\\\\?\\UNC\\", 8)) {
        WCHAR tmp_unc[2048];
        if (wcslen(fp_in + 8) + 3 >= ARRAYSIZE(tmp_unc)) return 0;
        tmp_unc[0] = L'\\'; tmp_unc[1] = L'\\';
        wcscpy(tmp_unc + 2, fp_in + 8);
        DWORD fn = GetFullPathNameW(tmp_unc, ARRAYSIZE(full), full, NULL);
        if (fn == 0 || fn >= ARRAYSIZE(full)) return 0;
    } else {
        if (!wcsncmp(fp_in, L"\\\\?\\", 4)) fp_in += 4;
        DWORD fn = GetFullPathNameW(fp_in, ARRAYSIZE(full), full, NULL);
        if (fn == 0 || fn >= ARRAYSIZE(full)) return 0;
    }
    xfer_strip_ext_and_trailing(full);

    // Walk up until we find the deepest existing ancestor so GetFinalPathNameByHandleW resolves junctions/reparse points
    WCHAR probe[2048];
    WCHAR suffix[2048];
    wcscpy(probe, full);
    suffix[0] = L'\0';
    HANDLE h = INVALID_HANDLE_VALUE;
    for (;;) {
        WCHAR ext_probe[2100];
        if (wcslen(probe) + 8 < ARRAYSIZE(ext_probe)) {
            wcscpy(ext_probe, probe);
            wb_extend(ext_probe, ARRAYSIZE(ext_probe));
            h = CreateFileW(ext_probe, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        }
        if (h != INVALID_HANDLE_VALUE) break;
        // Split off the last component into suffix
        WCHAR* sl = wcsrchr(probe, L'\\');
        if (!sl || (sl == probe + 2 && probe[1] == L':')) {
            // Try drive root itself (X:\)
            if (probe[0] && probe[1] == L':') {
                WCHAR root[4] = { probe[0], L':', L'\\', L'\0' };
                const WCHAR* rest = (probe[2] == L'\\') ? probe + 3 : probe + 2;
                if (rest[0]) {
                    WCHAR next_suf[2048];
                    int sn = suffix[0]
                        ? _snwprintf(next_suf, ARRAYSIZE(next_suf), L"%ls\\%ls", rest, suffix)
                        : _snwprintf(next_suf, ARRAYSIZE(next_suf), L"%ls", rest);
                    if (sn < 0 || sn >= (int)ARRAYSIZE(next_suf)) return 0;
                    wcscpy(suffix, next_suf);
                }
                h = CreateFileW(root, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
            }
            break;
        }
        WCHAR next_suf[2048];
        int sn = suffix[0]
            ? _snwprintf(next_suf, ARRAYSIZE(next_suf), L"%ls\\%ls", sl + 1, suffix)
            : _snwprintf(next_suf, ARRAYSIZE(next_suf), L"%ls", sl + 1);
        if (sn < 0 || sn >= (int)ARRAYSIZE(next_suf)) return 0;
        wcscpy(suffix, next_suf);
        *sl = L'\0';
    }

    WCHAR resolved[2048];
    if (h != INVALID_HANDLE_VALUE) {
        DWORD rn = GetFinalPathNameByHandleW(h, resolved, ARRAYSIZE(resolved), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        CloseHandle(h);
        if (rn == 0 || rn >= ARRAYSIZE(resolved)) return 0;
        xfer_strip_ext_and_trailing(resolved);
    } else {
        wcscpy(resolved, full);
        suffix[0] = L'\0';
    }

    if (suffix[0]) {
        size_t rl = wcslen(resolved);
        int tn = _snwprintf(out, cap, L"%ls%ls%ls", resolved, (rl && resolved[rl - 1] == L'\\') ? L"" : L"\\", suffix);
        if (tn <= 0 || (size_t)tn >= cap) return 0;
    } else {
        if (wcslen(resolved) >= cap) return 0;
        wcscpy(out, resolved);
    }
    xfer_strip_ext_and_trailing(out);
    return 1;
}

// Returns 1 if `dst` equals `src` OR lies inside `src` (including through junctions/reparse points,
// case differences, trailing slashes, or `\\?\` prefixes), or if canonicalization fails (fail closed).
// Returns 0 only when `dst` is proven NOT equal to or a descendant of `src` (e.g. sibling `C:\Data` vs `C:\Data2`).
static int xfer_is_same_or_descendant(const WCHAR* src, const WCHAR* dst) {
    WCHAR csrc[2048], cdst[2048];
    if (!xfer_canonicalize_path(src, csrc, ARRAYSIZE(csrc))) return 1;
    if (!xfer_canonicalize_path(dst, cdst, ARRAYSIZE(cdst))) return 1;
    size_t slen = wcslen(csrc);
    size_t dlen = wcslen(cdst);
    if (slen == 0 || dlen == 0) return 1;
    if (dlen < slen) return 0;
    if (_wcsnicmp(cdst, csrc, slen) != 0) return 0;
    if (dlen == slen) return 1;
    if (csrc[slen - 1] == L'\\') return 1;
    return cdst[slen] == L'\\' ? 1 : 0;
}

static int xfer_ensure_parent_dir(const WCHAR* file_path) {
    WCHAR parent[1460];
    size_t len = wcslen(file_path);
    if (len == 0 || len >= ARRAYSIZE(parent)) return 0;
    wcscpy(parent, file_path);
    WCHAR* sl = wcsrchr(parent, L'\\');
    if (!sl) return 1;
    *sl = L'\0';
    if (!parent[0]) return 1;
    return copy_directory(parent, 1);
}

// Pure read-only tree collector: validates self/descendant containment BEFORE touching disk,
// and NEVER creates destination directories during collection (directories are created lazily
// when copying files in xfer_copy_one_atomic so rejected/empty collections leave zero side effects).
static void xfer_collect_tree(const WCHAR* sdir, WCHAR* ddir, ManagedJob** arr, int* cnt, int* cap,
                              LONGLONG* tot_bytes, LONG* failed, int is_move, int depth) {
    if (depth == 0 && xfer_is_same_or_descendant(sdir, ddir)) { (*failed)++; return; }
    if (depth > 32 || wcslen(sdir) > 1095) { (*failed)++; return; }
    WCHAR pat[1100];
    _snwprintf(pat, 1099, L"%ls\\*", sdir);
    pat[1099] = L'\0';
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (hf == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) (*failed)++;
        return;
    }
    do {
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')))
            continue;
        size_t len = wcslen(fd.cFileName);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            wcslen(sdir) + len >= 1096 || wcslen(ddir) + len >= 1096) {
            (*failed)++;
            continue;
        }
        WCHAR cs[1100], cd[1100];
        _snwprintf(cs, 1099, L"%ls\\%ls", sdir, fd.cFileName); cs[1099] = L'\0';
        _snwprintf(cd, 1099, L"%ls\\%ls", ddir, fd.cFileName); cd[1099] = L'\0';
        if (!wb_extend(cs, 1100) || !wb_extend(cd, 1100)) { (*failed)++; continue; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            xfer_collect_tree(cs, cd, arr, cnt, cap, tot_bytes, failed, is_move, depth + 1);
        } else {
            uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (xfer_push_job(arr, cnt, cap, cs, cd, sz, is_move)) *tot_bytes += (LONGLONG)sz;
            else (*failed)++;
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

static int xfer_unique_dest(const WCHAR* dst, WCHAR* out, size_t cap) {
    if (GetFileAttributesW(dst) == INVALID_FILE_ATTRIBUTES) {
        if (wcslen(dst) >= cap) return 0;
        wcscpy(out, dst);
        return 1;
    }
    const WCHAR* slash = wcsrchr(dst, L'\\');
    const WCHAR* leaf = slash ? slash + 1 : dst;
    const WCHAR* dot = wcsrchr(leaf, L'.');
    size_t stem_len = dot ? (size_t)(dot - dst) : wcslen(dst);
    const WCHAR* ext = dot ? dot : L"";
    for (int k = 1; k < 10000; ++k) {
        int n = _snwprintf(out, cap - 1, L"%.*ls (%d)%ls", (int)stem_len, dst, k, ext);
        if (n <= 0 || (size_t)n >= cap) return 0;
        out[cap - 1] = L'\0';
        if (GetFileAttributesW(out) == INVALID_FILE_ATTRIBUTES) return 1;
    }
    return 0;
}

typedef struct {
    volatile LONG* cancel_ptr;
    volatile LONG* paused_ptr;
    HANDLE resume_evt;
    volatile LONGLONG* cur_file_done;
} XferCbCtx;

static DWORD CALLBACK xfer_progress_cb(
    LARGE_INTEGER TotalFileSize,
    LARGE_INTEGER TotalBytesTransferred,
    LARGE_INTEGER StreamSize,
    LARGE_INTEGER StreamBytesTransferred,
    DWORD dwStreamNumber,
    DWORD dwCallbackReason,
    HANDLE hSourceFile,
    HANDLE hDestinationFile,
    LPVOID lpData
) {
    (void)TotalFileSize; (void)StreamSize; (void)StreamBytesTransferred;
    (void)dwStreamNumber; (void)dwCallbackReason; (void)hSourceFile; (void)hDestinationFile;
    XferCbCtx* ctx = (XferCbCtx*)lpData;
    if (!ctx) return PROGRESS_CONTINUE;
    if (ctx->cur_file_done) InterlockedExchange64(ctx->cur_file_done, TotalBytesTransferred.QuadPart);
    while (ctx->paused_ptr && InterlockedCompareExchange(ctx->paused_ptr, 0, 0)) {
        if (ctx->cancel_ptr && InterlockedCompareExchange(ctx->cancel_ptr, 0, 0)) return PROGRESS_CANCEL;
        if (ctx->resume_evt) WaitForSingleObject(ctx->resume_evt, 60);
        else Sleep(40);
    }
    if (ctx->cancel_ptr && InterlockedCompareExchange(ctx->cancel_ptr, 0, 0)) return PROGRESS_CANCEL;
    return PROGRESS_CONTINUE;
}

// Atomic `.wbpart` file transfer with explicit collision policy & cleanup on cancel/error.
// Returns: 1 = copied, 2 = skipped, 0 = failed/cancelled.
static int xfer_copy_one_atomic(const WCHAR* src, const WCHAR* dst, LONG col_mode, int is_move,
                                XferCbCtx* cb, uint64_t* out_bytes) {
    if (out_bytes) *out_bytes = 0;
    WCHAR final_dst[1400];
    if (wcslen(dst) >= 1360) return 0;
    wcscpy(final_dst, dst);
    if (!xfer_ensure_parent_dir(final_dst)) return 0;

    DWORD exist = GetFileAttributesW(final_dst);
    if (exist != INVALID_FILE_ATTRIBUTES) {
        if (col_mode == FM_COL_SKIP) return 2;
        if (col_mode == FM_COL_RENAME) {
            if (!xfer_unique_dest(dst, final_dst, ARRAYSIZE(final_dst))) return 0;
        }
    }

    // Fast path for same-volume move when not overwriting or explicitly overwriting
    if (is_move && (col_mode == FM_COL_OVERWRITE || GetFileAttributesW(final_dst) == INVALID_FILE_ATTRIBUTES)) {
        DWORD mflags = (col_mode == FM_COL_OVERWRITE) ? MOVEFILE_REPLACE_EXISTING : 0;
        if (MoveFileExW(src, final_dst, mflags)) {
            WIN32_FILE_ATTRIBUTE_DATA fad;
            if (out_bytes && GetFileAttributesExW(final_dst, GetFileExInfoStandard, &fad))
                *out_bytes = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
            return 1;
        }
    }

    // Atomic staged temp path `<final_dst>.wbpart.<tid>` for interruption recovery
    WCHAR part[1460];
    _snwprintf(part, ARRAYSIZE(part) - 1, L"%ls.wbpart.%lu", final_dst, (unsigned long)GetCurrentThreadId());
    part[ARRAYSIZE(part) - 1] = L'\0';
    if (!wb_extend(part, ARRAYSIZE(part))) return 0;

    BOOL cancel_flag = FALSE;
    // CopyFileExW takes LPBOOL pbCancel; we also cancel cleanly inside xfer_progress_cb
    BOOL ok = CopyFileExW(src, part, xfer_progress_cb, cb, &cancel_flag, 0);
    if (!ok || (cb && cb->cancel_ptr && InterlockedCompareExchange(cb->cancel_ptr, 0, 0))) {
        DeleteFileW(part);
        return 0;
    }

    DWORD commit_flags = MOVEFILE_WRITE_THROUGH;
    if (col_mode == FM_COL_OVERWRITE) commit_flags |= MOVEFILE_REPLACE_EXISTING;
    if (!MoveFileExW(part, final_dst, commit_flags)) {
        // Race with another file created during copy under RENAME mode
        if (col_mode == FM_COL_RENAME && xfer_unique_dest(dst, final_dst, ARRAYSIZE(final_dst))) {
            if (!MoveFileExW(part, final_dst, MOVEFILE_WRITE_THROUGH)) {
                DeleteFileW(part);
                return 0;
            }
        } else {
            DeleteFileW(part);
            return 0;
        }
    }
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (out_bytes && GetFileAttributesExW(final_dst, GetFileExInfoStandard, &fad))
        *out_bytes = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    if (is_move) DeleteFileW(src);
    return 1;
}

static DWORD WINAPI xfer_worker_proc(LPVOID unused) {
    (void)unused;
    XferCbCtx cb = { &g_xfer.cancel, &g_xfer.paused, g_xfer.resume_evt, &g_xfer.cur_file_done };
    for (int i = 0; i < g_xfer.job_cnt; ++i) {
        if (InterlockedCompareExchange(&g_xfer.cancel, 0, 0)) break;
        const WCHAR* s = g_xfer.jobs[i].src;
        const WCHAR* d = g_xfer.jobs[i].dst;
        const WCHAR* bn = wcsrchr(s, L'\\');
        EnterCriticalSection(&g_xfer.cs);
        _snwprintf(g_xfer.cur_name, ARRAYSIZE(g_xfer.cur_name) - 1, L"%ls", bn ? bn + 1 : s);
        g_xfer.cur_name[ARRAYSIZE(g_xfer.cur_name) - 1] = L'\0';
        LeaveCriticalSection(&g_xfer.cs);

        InterlockedExchange64(&g_xfer.cur_file_done, 0);
        LONG mode = InterlockedCompareExchange(&g_xfer.collision_mode, 0, 0);
        uint64_t got = 0;
        int rc = xfer_copy_one_atomic(s, d, mode, g_xfer.jobs[i].is_move, &cb, &got);
        InterlockedExchange64(&g_xfer.cur_file_done, 0);
        if (rc == 1) {
            InterlockedIncrement(&g_xfer.files_done);
            InterlockedAdd64(&g_xfer.bytes_done, (LONGLONG)(got ? got : g_xfer.jobs[i].size));
        } else if (rc == 2) {
            InterlockedIncrement(&g_xfer.files_skipped);
            InterlockedAdd64(&g_xfer.bytes_done, (LONGLONG)g_xfer.jobs[i].size);
        } else {
            InterlockedIncrement(&g_xfer.files_failed);
        }
    }
    ULONGLONG el = GetTickCount64() - g_xfer.start_tick;
    if (el > g_xfer.paused_ms) el -= g_xfer.paused_ms;
    double secs = el > 0 ? ((double)el / 1000.0) : 0.001;
    double mibs = ((double)g_xfer.bytes_done / 1048576.0) / secs;
    int cancelled = InterlockedCompareExchange(&g_xfer.cancel, 0, 0);
    EnterCriticalSection(&g_xfer.cs);
    if (cancelled) {
        snprintf(g_xfer.last_summary, sizeof(g_xfer.last_summary),
            "Transfer cancelled (%ld copied, %ld skipped; partial files cleaned).",
            (long)g_xfer.files_done, (long)g_xfer.files_skipped);
    } else {
        snprintf(g_xfer.last_summary, sizeof(g_xfer.last_summary),
            "Transfer complete: %ld copied, %ld skipped, %ld failed (%.1f MiB/s).",
            (long)g_xfer.files_done, (long)g_xfer.files_skipped, (long)g_xfer.files_failed, mibs);
    }
    LeaveCriticalSection(&g_xfer.cs);
    g_xfer.finished_tick = GetTickCount64();
    g_xfer.just_finished = 1;
    InterlockedExchange(&g_xfer.active, 0);
    return 0;
}

static void fm_xfer_toggle_pause(void) {
    if (!InterlockedCompareExchange(&g_xfer.active, 0, 0)) return;
    if (InterlockedCompareExchange(&g_xfer.paused, 0, 0)) {
        if (g_xfer.pause_started) g_xfer.paused_ms += GetTickCount64() - g_xfer.pause_started;
        g_xfer.pause_started = 0;
        InterlockedExchange(&g_xfer.paused, 0);
        SetEvent(g_xfer.resume_evt);
    } else {
        g_xfer.pause_started = GetTickCount64();
        ResetEvent(g_xfer.resume_evt);
        InterlockedExchange(&g_xfer.paused, 1);
    }
}

static void fm_xfer_cancel(void) {
    if (!InterlockedCompareExchange(&g_xfer.active, 0, 0)) return;
    InterlockedExchange(&g_xfer.cancel, 1);
    InterlockedExchange(&g_xfer.paused, 0);
    SetEvent(g_xfer.resume_evt);
}

static void fm_xfer_cycle_collision(void) {
    LONG cur = InterlockedCompareExchange(&g_xfer.collision_mode, 0, 0);
    InterlockedExchange(&g_xfer.collision_mode, (cur + 1) % 3);
}

static int fm_start_managed_paste(HWND hwnd, const char* dest_dir_u8) {
    xfer_init_once();
    if (InterlockedCompareExchange(&g_xfer.active, 0, 0)) {
        strcpy(g_status, "A managed transfer is already running. Pause or cancel it first.");
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    if (!OpenClipboard(hwnd)) return 0;
    HANDLE hdrop = GetClipboardData(CF_HDROP);
    int is_cut = 0;
    UINT fmt_eff = RegisterClipboardFormatW(L"Preferred DropEffect");
    HANDLE heff = fmt_eff ? GetClipboardData(fmt_eff) : NULL;
    if (heff) {
        DWORD* pe = (DWORD*)GlobalLock(heff);
        if (pe) { if (*pe & DROPEFFECT_MOVE) is_cut = 1; GlobalUnlock(heff); }
    }
    if (!hdrop) {
        CloseClipboard();
        strcpy(g_status, "Clipboard does not contain files to transfer.");
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    WCHAR wdst_root[1100];
    if (!utf8_to_wide_ext(dest_dir_u8, wdst_root, ARRAYSIZE(wdst_root))) { CloseClipboard(); return 0; }

    ManagedJob* jobs = NULL;
    int jcnt = 0, jcap = 0;
    LONGLONG tot_b = 0;
    LONG fail_collect = 0;
    int self_blocked = 0;
    UINT nfiles = DragQueryFileW((HDROP)hdrop, 0xFFFFFFFF, NULL, 0);
    for (UINT i = 0; i < nfiles; ++i) {
        WCHAR src[1100];
        if (!DragQueryFileW((HDROP)hdrop, i, src, ARRAYSIZE(src))) continue;
        if (!wb_extend(src, ARRAYSIZE(src))) continue;
        const WCHAR* leaf = wcsrchr(src, L'\\');
        leaf = leaf ? leaf + 1 : src;
        if (!leaf[0]) continue;
        WCHAR dst[1100];
        size_t dl = wcslen(wdst_root);
        _snwprintf(dst, ARRAYSIZE(dst) - 1, L"%ls%ls%ls", wdst_root, (dl && wdst_root[dl - 1] == L'\\') ? L"" : L"\\", leaf);
        dst[ARRAYSIZE(dst) - 1] = L'\0';
        if (!wb_extend(dst, ARRAYSIZE(dst))) continue;
        DWORD attr = GetFileAttributesW(src);
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) { fail_collect++; continue; }
        if (attr & FILE_ATTRIBUTE_DIRECTORY) {
            if (xfer_is_same_or_descendant(src, wdst_root) || xfer_is_same_or_descendant(src, dst)) {
                fail_collect++;
                self_blocked = 1;
                continue;
            }
            xfer_collect_tree(src, dst, &jobs, &jcnt, &jcap, &tot_b, &fail_collect, is_cut, 0);
        } else {
            WIN32_FILE_ATTRIBUTE_DATA fad;
            uint64_t sz = 0;
            if (GetFileAttributesExW(src, GetFileExInfoStandard, &fad))
                sz = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
            if (xfer_push_job(&jobs, &jcnt, &jcap, src, dst, sz, is_cut)) tot_b += (LONGLONG)sz;
            else fail_collect++;
        }
    }
    CloseClipboard();
    if (jcnt == 0) {
        xfer_free_jobs(jobs, jcnt);
        strcpy(g_status, self_blocked
            ? "Cannot paste a folder into itself or a subfolder."
            : "No transferable files found on clipboard.");
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    if (g_xfer.worker) { CloseHandle(g_xfer.worker); g_xfer.worker = NULL; }
    xfer_free_jobs(g_xfer.jobs, g_xfer.job_cnt);
    g_xfer.jobs = jobs;
    g_xfer.job_cnt = jcnt;
    g_xfer.job_cap = jcap;
    g_xfer.files_total = jcnt;
    g_xfer.files_done = 0;
    g_xfer.files_skipped = 0;
    g_xfer.files_failed = fail_collect;
    g_xfer.bytes_total = tot_b;
    g_xfer.bytes_done = 0;
    g_xfer.cur_file_done = 0;
    g_xfer.start_tick = GetTickCount64();
    g_xfer.paused_ms = 0;
    g_xfer.pause_started = 0;
    g_xfer.just_finished = 0;
    InterlockedExchange(&g_xfer.cancel, 0);
    InterlockedExchange(&g_xfer.paused, 0);
    SetEvent(g_xfer.resume_evt);
    InterlockedExchange(&g_xfer.active, 1);
    g_xfer.worker = CreateThread(NULL, 0, xfer_worker_proc, NULL, 0, NULL);
    if (!g_xfer.worker) {
        InterlockedExchange(&g_xfer.active, 0);
        strcpy(g_status, "Could not start transfer worker.");
        return 0;
    }
    SetTimer(hwnd, 28, 120, NULL);
    InvalidateRect(hwnd, NULL, FALSE);
    return 1;
}

static int fm_xfer_bar_visible(void) {
    if (InterlockedCompareExchange(&g_xfer.active, 0, 0)) return 1;
    if (g_xfer.just_finished && (GetTickCount64() - g_xfer.finished_tick) < 4500) return 1;
    return 0;
}

static void fm_paint_xfer_bar(HDC mem, int W, int H) {
    if (!fm_xfer_bar_visible()) {
        SetRectEmpty(&g_xfer.rc_bar);
        SetRectEmpty(&g_xfer.rc_pause);
        SetRectEmpty(&g_xfer.rc_cancel);
        SetRectEmpty(&g_xfer.rc_col);
        return;
    }
    int y1 = H - fsc(28), y0 = y1 - fsc(42);
    RECT bar = { fsc(8), y0, W - fsc(10), y1 - fsc(2) };
    g_xfer.rc_bar = bar;
    fm_draw_box(mem, bar, fsc(6), wb.panel, wb.border_subtle);

    int active = InterlockedCompareExchange(&g_xfer.active, 0, 0);
    int paused = InterlockedCompareExchange(&g_xfer.paused, 0, 0);
    LONG col = InterlockedCompareExchange(&g_xfer.collision_mode, 0, 0);
    LONGLONG tot = g_xfer.bytes_total > 0 ? g_xfer.bytes_total : 1;
    LONGLONG cur = g_xfer.bytes_done + g_xfer.cur_file_done;
    if (cur > tot) cur = tot;
    double pct = (double)cur / (double)tot;
    if (!active && !g_xfer.cancel) pct = 1.0;

    int btn_w = fsc(74), col_w = fsc(108), gap = fsc(6);
    int rx = bar.right - fsc(8);
    g_xfer.rc_cancel = (RECT){ rx - btn_w, bar.top + fsc(7), rx, bar.bottom - fsc(7) };
    rx -= btn_w + gap;
    g_xfer.rc_pause = (RECT){ rx - btn_w, bar.top + fsc(7), rx, bar.bottom - fsc(7) };
    rx -= btn_w + gap;
    g_xfer.rc_col = (RECT){ rx - col_w, bar.top + fsc(7), rx, bar.bottom - fsc(7) };
    rx -= col_w + fsc(12);

    // Progress rail
    RECT rail = { bar.left + fsc(10), bar.bottom - fsc(10), rx, bar.bottom - fsc(5) };
    if (rail.right > rail.left + fsc(20)) {
        fm_draw_box(mem, rail, fsc(3), wb.bg, wb.border_subtle);
        int fw = (int)((rail.right - rail.left) * pct);
        if (fw > 2) {
            RECT fill = { rail.left, rail.top, rail.left + fw, rail.bottom };
            HBRUSH ab = CreateSolidBrush(paused ? wb.muted : wb.accent);
            FillRect(mem, &fill, ab);
            DeleteObject(ab);
        }
    }

    // Status text (files, MiB/s, ETA)
    char line[320];
    if (active) {
        ULONGLONG el = GetTickCount64() - g_xfer.start_tick;
        ULONGLONG pms = g_xfer.paused_ms + (paused && g_xfer.pause_started ? (GetTickCount64() - g_xfer.pause_started) : 0);
        if (el > pms) el -= pms; else el = 1;
        double sec = (double)el / 1000.0;
        double mibs = sec > 0.05 ? (((double)cur / 1048576.0) / sec) : 0.0;
        double rem_b = (double)(tot > cur ? (tot - cur) : 0);
        unsigned eta = (mibs > 0.05) ? (unsigned)(rem_b / (mibs * 1048576.0)) : 0;
        char cname[96] = "";
        EnterCriticalSection(&g_xfer.cs);
        WideCharToMultiByte(CP_UTF8, 0, g_xfer.cur_name, -1, cname, sizeof(cname) - 1, NULL, NULL);
        LeaveCriticalSection(&g_xfer.cs);
        snprintf(line, sizeof(line), "%s %ld/%ld (%.0f%%)  ·  %.1f MiB/s  ·  ETA %02u:%02u  ·  %s",
            paused ? "Paused" : "Copying",
            (long)(g_xfer.files_done + g_xfer.files_skipped), (long)g_xfer.files_total,
            pct * 100.0, mibs, eta / 60, eta % 60, cname);
    } else {
        EnterCriticalSection(&g_xfer.cs);
        snprintf(line, sizeof(line), "%s", g_xfer.last_summary);
        LeaveCriticalSection(&g_xfer.cs);
    }
    WCHAR wl[320] = {0};
    MultiByteToWideChar(CP_UTF8, 0, line, -1, wl, 319);
    RECT tr = { bar.left + fsc(10), bar.top + fsc(4), rx, bar.bottom - fsc(12) };
    SelectObject(mem, g_fm_fs);
    SetTextColor(mem, wb.text);
    DrawTextW(mem, wl, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    if (active) {
        const WCHAR* col_lbl = col == FM_COL_OVERWRITE ? L"On clash: Overwrite" :
                               (col == FM_COL_SKIP ? L"On clash: Skip" : L"On clash: Rename");
        fm_draw_box(mem, g_xfer.rc_col, fsc(4), wb.bg, wb.border_control);
        SetTextColor(mem, wb.muted);
        DrawTextW(mem, col_lbl, -1, &g_xfer.rc_col, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        fm_draw_box(mem, g_xfer.rc_pause, fsc(4), paused ? wb.selection : wb.bg, wb.border_control);
        SetTextColor(mem, wb.text);
        DrawTextW(mem, paused ? L"Resume" : L"Pause", -1, &g_xfer.rc_pause, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        fm_draw_box(mem, g_xfer.rc_cancel, fsc(4), wb.bg, wb.border_control);
        SetTextColor(mem, wb.accent_text);
        DrawTextW(mem, L"Cancel", -1, &g_xfer.rc_cancel, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        SetRectEmpty(&g_xfer.rc_pause);
        SetRectEmpty(&g_xfer.rc_cancel);
        SetRectEmpty(&g_xfer.rc_col);
    }
}

// Exported CLI entry point for deterministic testing of atomic `.wbpart` transfer + collision policies!
int32_t wb_files_transfer_copy(const uint8_t* src_u8, size_t slen, const uint8_t* dst_u8, size_t dlen,
                               uint32_t col_mode, uint8_t* out_buf, size_t out_cap) {
    char s[4096], d[4096];
    if (!slen || !dlen || slen >= sizeof(s) || dlen >= sizeof(d) || !out_buf || out_cap < 64) return 0;
    copy_u8_z(src_u8, slen, s, sizeof(s));
    copy_u8_z(dst_u8, dlen, d, sizeof(d));
    WCHAR ws[1100], wd[1100];
    if (!utf8_to_wide_ext(s, ws, ARRAYSIZE(ws)) || !utf8_to_wide_ext(d, wd, ARRAYSIZE(wd))) return 0;

    ULONGLONG t0 = GetTickCount64();
    DWORD attr = GetFileAttributesW(ws);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return 0;

    ManagedJob* jobs = NULL;
    int jcnt = 0, jcap = 0;
    LONGLONG tot_b = 0;
    LONG failed = 0, copied = 0, skipped = 0;
    uint64_t bytes_copied = 0;

    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        if (xfer_is_same_or_descendant(ws, wd)) {
            int n = snprintf((char*)out_buf, out_cap,
                "{\"copied\":0,\"skipped\":0,\"failed\":1,\"error\":\"self_or_descendant\",\"bytes\":0,\"elapsed_ms\":0,\"mibs\":0.00,\"atomic_wbpart\":true}");
            return n > 0 ? n : 0;
        }
        xfer_collect_tree(ws, wd, &jobs, &jcnt, &jcap, &tot_b, &failed, 0, 0);
    } else {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        uint64_t sz = 0;
        if (GetFileAttributesExW(ws, GetFileExInfoStandard, &fad))
            sz = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        if (xfer_push_job(&jobs, &jcnt, &jcap, ws, wd, sz, 0)) tot_b += (LONGLONG)sz;
        else failed++;
    }

    volatile LONG cancel = 0, paused = 0;
    volatile LONGLONG cur_done = 0;
    XferCbCtx cb = { &cancel, &paused, NULL, &cur_done };
    for (int i = 0; i < jcnt; ++i) {
        uint64_t got = 0;
        int rc = xfer_copy_one_atomic(jobs[i].src, jobs[i].dst, (LONG)col_mode, 0, &cb, &got);
        if (rc == 1) { copied++; bytes_copied += got; }
        else if (rc == 2) skipped++;
        else failed++;
    }
    xfer_free_jobs(jobs, jcnt);
    ULONGLONG el = GetTickCount64() - t0;
    double mibs = el > 0 ? (((double)bytes_copied / 1048576.0) / ((double)el / 1000.0)) : 0.0;
    int n = snprintf((char*)out_buf, out_cap,
        "{\"copied\":%ld,\"skipped\":%ld,\"failed\":%ld,\"bytes\":%llu,\"elapsed_ms\":%llu,\"mibs\":%.2f,\"atomic_wbpart\":true}",
        (long)copied, (long)skipped, (long)failed, (unsigned long long)bytes_copied, (unsigned long long)el, mibs);
    return n > 0 ? n : 0;
}

#endif
