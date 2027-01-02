// WinBlood Files — Self-CLI Bridge (for Pure-Blood Archive/Duplicate Engines),
// Native Bulk Rename Dialog (with Live Collision Preview + Undo), Duplicate Finder & Open With.
#ifndef WB_FILES_DIALOGS_H
#define WB_FILES_DIALOGS_H

#define WM_FM_ASYNC_DONE (WM_APP + 13)

// Quietly invokes our own wb-files.exe CLI subcommand (pure-Blood archive/duplicate engines)
// with CREATE_NO_WINDOW and captures UTF-8 stdout without blocking or duplicating code!
static int fm_run_self_cli(const WCHAR* args, char** out_buf, size_t* out_len, DWORD timeout_ms) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    WCHAR exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return -1;

    size_t cmd_cap = wcslen(exe) + wcslen(args) + 16;
    WCHAR* cmd = (WCHAR*)malloc(cmd_cap * sizeof(WCHAR));
    if (!cmd) return -1;
    _snwprintf(cmd, cmd_cap - 1, L"\"%ls\" %ls", exe, args);
    cmd[cmd_cap - 1] = L'\0';

    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE rpipe = NULL, wpipe = NULL;
    if (!CreatePipe(&rpipe, &wpipe, &sa, 0)) { free(cmd); return -1; }
    SetHandleInformation(rpipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si; memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wpipe;
    si.hStdError = wpipe;
    PROCESS_INFORMATION pi; memset(&pi, 0, sizeof(pi));

    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wpipe);
    free(cmd);
    if (!ok) { CloseHandle(rpipe); return -1; }

    size_t cap = 16384, len = 0;
    char* buf = (char*)malloc(cap);
    if (buf) {
        DWORD got = 0;
        ULONGLONG t0 = GetTickCount64();
        while (ReadFile(rpipe, buf + len, (DWORD)(cap - len - 1), &got, NULL) && got > 0) {
            len += got;
            if (len + 4096 >= cap) {
                if (cap >= 16 * 1024 * 1024) break;
                size_t nc = cap * 2;
                char* nb = (char*)realloc(buf, nc);
                if (!nb) break;
                buf = nb; cap = nc;
            }
            if (timeout_ms && (GetTickCount64() - t0) > timeout_ms) break;
        }
        buf[len] = '\0';
    }
    CloseHandle(rpipe);
    DWORD wait = WaitForSingleObject(pi.hProcess, timeout_ms ? timeout_ms : 60000);
    DWORD ec = 1;
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &ec);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (out_buf) *out_buf = buf; else free(buf);
    if (out_len) *out_len = len;
    return (int)ec;
}

typedef struct {
    int kind; // 1 = archive_create, 2 = archive_extract, 3 = duplicates
    WCHAR* cmd;
    char ok_msg[220];
    char fail_msg[220];
} FmAsyncCliJob;

typedef struct {
    int kind;
    int exit_code;
    char msg[240];
    char* output;
} FmAsyncCliRes;

static volatile LONG g_cli_busy = 0;

static DWORD WINAPI fm_async_cli_thr(LPVOID param) {
    FmAsyncCliJob* job = (FmAsyncCliJob*)param;
    char* out = NULL; size_t olen = 0;
    int ec = fm_run_self_cli(job->cmd, &out, &olen, 300000);
    FmAsyncCliRes* res = (FmAsyncCliRes*)calloc(1, sizeof(FmAsyncCliRes));
    if (res) {
        res->kind = job->kind;
        res->exit_code = ec;
        res->output = out;
        snprintf(res->msg, sizeof(res->msg), "%s", ec == 0 ? job->ok_msg : job->fail_msg);
        if (!IsWindow(g_fm_hwnd) || !PostMessageW(g_fm_hwnd, WM_FM_ASYNC_DONE, 0, (LPARAM)res)) {
            free(res->output); free(res);
        }
    } else {
        free(out);
    }
    free(job->cmd);
    free(job);
    InterlockedExchange(&g_cli_busy, 0);
    return 0;
}

static void fm_launch_async_cli(int kind, const WCHAR* cmd, const char* busy_msg, const char* ok_msg, const char* fail_msg) {
    if (InterlockedCompareExchange(&g_cli_busy, 1, 0) != 0) {
        strcpy(g_status, "Another archive or scan operation is currently running.");
        InvalidateRect(g_fm_hwnd, NULL, FALSE);
        return;
    }
    FmAsyncCliJob* job = (FmAsyncCliJob*)calloc(1, sizeof(FmAsyncCliJob));
    if (!job) { InterlockedExchange(&g_cli_busy, 0); return; }
    job->kind = kind;
    job->cmd = _wcsdup(cmd);
    snprintf(job->ok_msg, sizeof(job->ok_msg), "%s", ok_msg);
    snprintf(job->fail_msg, sizeof(job->fail_msg), "%s", fail_msg);
    snprintf(g_status, sizeof(g_status), "%s", busy_msg);
    InvalidateRect(g_fm_hwnd, NULL, FALSE);
    HANDLE ht = CreateThread(NULL, 0, fm_async_cli_thr, job, 0, NULL);
    if (ht) CloseHandle(ht);
    else { free(job->cmd); free(job); InterlockedExchange(&g_cli_busy, 0); }
}

// "Open with..." standard Windows file association dialog (shell32.dll)
static void fm_open_with_selected(HWND hwnd) {
    WCHAR path[1400];
    if (!fm_item_path(path, ARRAYSIZE(path))) return;
    const WCHAR* p = path;
    if (!wcsncmp(p, L"\\\\?\\", 4) && wcslen(p + 4) < MAX_PATH && wcsncmp(p + 4, L"UNC\\", 4) != 0) p += 4;
    OPENASINFO oai;
    memset(&oai, 0, sizeof(oai));
    oai.pcszFile = p;
    oai.oaifInFlags = OAIF_ALLOW_REGISTRATION | OAIF_EXEC;
    SHOpenWithDialog(hwnd, &oai);
}

// ============================================================================
// Duplicate Finder Report Presentation (Read-Only, Never Auto-Deletes!)
// ============================================================================

static void fm_show_duplicates_report(HWND hwnd, const char* json) {
    if (!json || !json[0]) {
        MessageBoxW(hwnd, L"Duplicate scan returned no output.", L"Duplicate Finder", MB_OK | MB_ICONINFORMATION);
        return;
    }
    unsigned long long scanned = 0, groups = 0, wasted = 0;
    const char* ps = strstr(json, "\"scanned_files\":"); if (ps) scanned = strtoull(ps + 16, NULL, 10);
    const char* pg = strstr(json, "\"group_count\":");   if (pg) groups = strtoull(pg + 14, NULL, 10);
    const char* pw = strstr(json, "\"total_wasted_bytes\":"); if (pw) wasted = strtoull(pw + 21, NULL, 10);

    char szw[32]; fm_fmt_sz(wasted, szw, sizeof(szw));
    char msg[4096];
    int pos = snprintf(msg, sizeof(msg),
        "Scanned %llu non-empty files (exact SHA-256 verified).\n"
        "Duplicate groups: %llu  |  Reclaimable space: %s\n"
        "(Read-only report; no files are deleted automatically.)\n",
        scanned, groups, szw);

    if (groups == 0) {
        snprintf(msg + pos, sizeof(msg) - (size_t)pos, "\nNo exact duplicate files found in this folder.");
    } else {
        // Extract up to first 12 duplicate paths for concise display
        const char* cur = json;
        int shown = 0;
        while ((cur = strstr(cur, "\"paths\":[")) != NULL && shown < 8 && pos < (int)sizeof(msg) - 320) {
            cur += 9;
            pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, "\nGroup %d:\n", shown + 1);
            const char* end = strchr(cur, ']');
            if (!end) break;
            const char* q = cur;
            while (q < end && pos < (int)sizeof(msg) - 200) {
                q = strchr(q, '"'); if (!q || q >= end) break; q++;
                const char* q2 = q;
                while (q2 < end && *q2 && !(*q2 == '"' && q2[-1] != '\\')) q2++;
                if (q2 >= end) break;
                char item[300]; size_t il = (size_t)(q2 - q); if (il >= sizeof(item)) il = sizeof(item) - 1;
                size_t d = 0;
                for (size_t k = 0; k < il && d + 1 < sizeof(item); ++k) {
                    if (q[k] == '\\' && k + 1 < il && q[k + 1] == '\\') { item[d++] = '\\'; k++; }
                    else item[d++] = q[k];
                }
                item[d] = '\0';
                pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, "  - %s\n", item);
                q = q2 + 1;
            }
            shown++;
        }
    }
    WCHAR wmsg[4096] = {0};
    MultiByteToWideChar(CP_UTF8, 0, msg, -1, wmsg, 4095);
    MessageBoxW(hwnd, wmsg, L"WinBlood Files — Exact Duplicate Finder (SHA-256)", MB_OK | MB_ICONINFORMATION);
}

// ============================================================================
// Native Bulk Rename Dialog (Prefix with {n}, Find/Replace, Collision Check, Undo!)
// ============================================================================

typedef struct {
    int count;
    char (*old_names)[780];
    char (*new_names)[780];
    int* conflicts;
    int has_conflict;
    HWND ed_prefix, ed_find, ed_replace, lb_preview, bt_apply;
    int accepted;
} BulkRenameCtx;

static void br_append_checked(char* dst, size_t cap, size_t* off, const char* src, size_t n, int* overflowed) {
    if (!cap) { *overflowed = 1; return; }
    if (*off >= cap - 1) {
        if (n > 0) *overflowed = 1;
        dst[cap - 1] = '\0';
        return;
    }
    size_t rem = cap - 1 - *off;
    if (n > rem) {
        if (rem > 0) { memcpy(dst + *off, src, rem); *off += rem; }
        dst[*off] = '\0';
        *overflowed = 1;
        return;
    }
    if (n > 0) { memcpy(dst + *off, src, n); *off += n; }
    dst[*off] = '\0';
}

static int br_is_reserved_win_name(const char* name) {
    char stem[16];
    size_t n = 0;
    while (name[n] && name[n] != '.' && n + 1 < sizeof(stem)) {
        char ch = name[n];
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - ('a' - 'A'));
        stem[n++] = ch;
    }
    // Trim trailing spaces before dot (Windows treats "CON .txt" as reserved)
    while (n > 0 && stem[n - 1] == ' ') n--;
    stem[n] = '\0';
    if (n == 3) {
        if (!strcmp(stem, "CON") || !strcmp(stem, "PRN") || !strcmp(stem, "AUX") || !strcmp(stem, "NUL")) return 1;
    } else if (n == 4) {
        if ((!strncmp(stem, "COM", 3) || !strncmp(stem, "LPT", 3)) && stem[3] >= '1' && stem[3] <= '9') return 1;
    }
    return 0;
}

static void br_compute_plan(BulkRenameCtx* c, const char* pref, const char* fnd, const char* rep) {
    c->has_conflict = 0;
    size_t flen = strlen(fnd);
    size_t rlen = strlen(rep);
    for (int i = 0; i < c->count; ++i) {
        c->conflicts[i] = 0;
        int overflowed = 0;

        // 1. Bounds-safe {n} expansion in prefix
        char pexp[256];
        size_t po = 0;
        pexp[0] = '\0';
        for (size_t k = 0; pref[k]; ++k) {
            if (pref[k] == '{' && pref[k + 1] == 'n' && pref[k + 2] == '}') {
                char num[32];
                int nlen = snprintf(num, sizeof(num), "%d", i + 1);
                if (nlen > 0) br_append_checked(pexp, sizeof(pexp), &po, num, (size_t)nlen, &overflowed);
                k += 2;
            } else {
                br_append_checked(pexp, sizeof(pexp), &po, &pref[k], 1, &overflowed);
            }
        }

        // 2. Bounds-safe Find/Replace on old name (never advances past sizeof(body) - 1)
        char body[780];
        size_t bo = 0;
        body[0] = '\0';
        if (flen > 0) {
            const char* s = c->old_names[i];
            while (*s) {
                const char* hit = strstr(s, fnd);
                if (!hit) {
                    br_append_checked(body, sizeof(body), &bo, s, strlen(s), &overflowed);
                    break;
                }
                br_append_checked(body, sizeof(body), &bo, s, (size_t)(hit - s), &overflowed);
                br_append_checked(body, sizeof(body), &bo, rep, rlen, &overflowed);
                s = hit + flen;
            }
        } else {
            br_append_checked(body, sizeof(body), &bo, c->old_names[i], strlen(c->old_names[i]), &overflowed);
        }

        // 3. Combine prefix + body with exact overflow tracking
        size_t no = 0;
        c->new_names[i][0] = '\0';
        br_append_checked(c->new_names[i], 780, &no, pexp, po, &overflowed);
        br_append_checked(c->new_names[i], 780, &no, body, bo, &overflowed);

        // 4. Validate filename characters, UTF-16 length (<= 255 code units), and reserved names
        int bad_ctrl = 0;
        for (size_t k = 0; k < no; ++k) {
            if ((unsigned char)c->new_names[i][k] < 0x20) { bad_ctrl = 1; break; }
        }
        int wlen = (no > 0) ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, c->new_names[i], -1, NULL, 0) : 0;
        if (overflowed || no == 0 || bad_ctrl || wlen <= 1 || (wlen - 1) > 255 ||
            strpbrk(c->new_names[i], "\\/:*?\"<>|") ||
            c->new_names[i][no - 1] == '.' || c->new_names[i][no - 1] == ' ' ||
            br_is_reserved_win_name(c->new_names[i])) {
            c->conflicts[i] = 1;
            c->has_conflict = 1;
        }
    }
    // Check case-insensitive duplicate targets inside batch or existing non-selected rows
    for (int i = 0; i < c->count; ++i) {
        for (int j = 0; j < i; ++j) {
            if (_stricmp(c->new_names[i], c->new_names[j]) == 0) {
                c->conflicts[i] = 1; c->has_conflict = 1;
            }
        }
        if (_stricmp(c->new_names[i], c->old_names[i]) != 0) {
            for (int r = 0; r < g_row_cnt; ++r) {
                if (!picked[r] && _stricmp(g_rows[r].name, c->new_names[i]) == 0) {
                    c->conflicts[i] = 1; c->has_conflict = 1;
                }
            }
        }
    }
}

static void br_refresh_preview(BulkRenameCtx* c) {
    WCHAR wp[128] = L"", wf[128] = L"", wr[128] = L"";
    GetWindowTextW(c->ed_prefix, wp, 127);
    GetWindowTextW(c->ed_find, wf, 127);
    GetWindowTextW(c->ed_replace, wr, 127);
    char p[256] = "", f[256] = "", r[256] = "";
    WideCharToMultiByte(CP_UTF8, 0, wp, -1, p, sizeof(p) - 1, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, wf, -1, f, sizeof(f) - 1, NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, wr, -1, r, sizeof(r) - 1, NULL, NULL);
    br_compute_plan(c, p, f, r);

    SendMessageW(c->lb_preview, LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < c->count; ++i) {
        char line[1640];
        snprintf(line, sizeof(line), "%s%s  ->  %s",
            c->conflicts[i] ? "[CONFLICT] " : "", c->old_names[i], c->new_names[i]);
        WCHAR wl[1024] = {0};
        MultiByteToWideChar(CP_UTF8, 0, line, -1, wl, 1023);
        SendMessageW(c->lb_preview, LB_ADDSTRING, 0, (LPARAM)wl);
    }
    EnableWindow(c->bt_apply, !c->has_conflict);
}

static LRESULT CALLBACK br_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    BulkRenameCtx* c = (BulkRenameCtx*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_COMMAND:
            if (!c) break;
            if (HIWORD(wp) == EN_CHANGE) { br_refresh_preview(c); return 0; }
            if (LOWORD(wp) == IDOK && !c->has_conflict) { c->accepted = 1; DestroyWindow(hwnd); return 0; }
            if (LOWORD(wp) == IDCANCEL) { c->accepted = 0; DestroyWindow(hwnd); return 0; }
            break;
        case WM_CLOSE:
            if (c) c->accepted = 0;
            DestroyWindow(hwnd);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void fm_show_bulk_rename_dialog(HWND parent) {
    if (pick_count < 2 || g_tabs[g_tab_cur].is_archive) return;
    BulkRenameCtx ctx; memset(&ctx, 0, sizeof(ctx));
    ctx.count = pick_count;
    ctx.old_names = (char(*)[780])calloc((size_t)ctx.count, 780);
    ctx.new_names = (char(*)[780])calloc((size_t)ctx.count, 780);
    ctx.conflicts = (int*)calloc((size_t)ctx.count, sizeof(int));
    if (!ctx.old_names || !ctx.new_names || !ctx.conflicts) {
        free(ctx.old_names); free(ctx.new_names); free(ctx.conflicts);
        return;
    }
    int k = 0;
    for (int i = 0; i < g_vis_cnt && k < ctx.count; ++i) {
        if (picked[g_vis[i]]) snprintf(ctx.old_names[k++], 780, "%s", g_rows[g_vis[i]].name);
    }
    ctx.count = k;

    HINSTANCE hi = GetModuleHandleW(NULL);
    static int br_reg = 0;
    if (!br_reg) {
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc = br_wnd_proc;
        wc.hInstance = hi;
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = L"WinBloodBulkRename";
        RegisterClassExW(&wc);
        br_reg = 1;
    }

    int dw = fsc(540), dh = fsc(410);
    RECT pr; GetWindowRect(parent, &pr);
    int dx = pr.left + ((pr.right - pr.left) - dw) / 2;
    int dy = pr.top + ((pr.bottom - pr.top) - dh) / 2;
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"WinBloodBulkRename", L"Bulk Rename",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, dx, dy, dw, dh, parent, NULL, hi, NULL);
    if (!dlg) { free(ctx.old_names); free(ctx.new_names); free(ctx.conflicts); return; }
    SetWindowLongPtrW(dlg, GWLP_USERDATA, (LONG_PTR)&ctx);

    int pad = fsc(14), lw = fsc(126), ew = dw - fsc(168), y = fsc(14), rh = fsc(24);
    CreateWindowW(L"STATIC", L"Prefix ({n} = #):", WS_CHILD | WS_VISIBLE, pad, y + fsc(3), lw, rh, dlg, NULL, hi, NULL);
    ctx.ed_prefix = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, pad + lw, y, ew, rh, dlg, (HMENU)201, hi, NULL);
    y += fsc(32);
    CreateWindowW(L"STATIC", L"Find text:", WS_CHILD | WS_VISIBLE, pad, y + fsc(3), lw, rh, dlg, NULL, hi, NULL);
    ctx.ed_find = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, pad + lw, y, ew, rh, dlg, (HMENU)202, hi, NULL);
    y += fsc(32);
    CreateWindowW(L"STATIC", L"Replace with:", WS_CHILD | WS_VISIBLE, pad, y + fsc(3), lw, rh, dlg, NULL, hi, NULL);
    ctx.ed_replace = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, pad + lw, y, ew, rh, dlg, (HMENU)203, hi, NULL);
    y += fsc(36);
    ctx.lb_preview = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOINTEGRALHEIGHT,
        pad, y, dw - pad * 2 - fsc(12), dh - y - fsc(86), dlg, (HMENU)204, hi, NULL);

    int by = dh - fsc(74);
    ctx.bt_apply = CreateWindowW(L"BUTTON", L"Rename", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
        dw - fsc(206), by, fsc(90), fsc(28), dlg, (HMENU)IDOK, hi, NULL);
    HWND bt_cancel = CreateWindowW(L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE,
        dw - fsc(108), by, fsc(90), fsc(28), dlg, (HMENU)IDCANCEL, hi, NULL);

    HWND ctrls[] = { ctx.ed_prefix, ctx.ed_find, ctx.ed_replace, ctx.lb_preview, ctx.bt_apply, bt_cancel };
    for (int i = 0; i < (int)ARRAYSIZE(ctrls); ++i) SendMessageW(ctrls[i], WM_SETFONT, (WPARAM)g_fm_fs, TRUE);
    br_refresh_preview(&ctx);

    EnableWindow(parent, FALSE);
    SetFocus(ctx.ed_prefix);
    MSG m;
    while (IsWindow(dlg) && GetMessageW(&m, NULL, 0, 0) > 0) {
        if (m.hwnd == dlg || IsChild(dlg, m.hwnd)) {
            if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) { DestroyWindow(dlg); continue; }
            if (m.message == WM_KEYDOWN && m.wParam == VK_RETURN && !ctx.has_conflict) { ctx.accepted = 1; DestroyWindow(dlg); continue; }
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    EnableWindow(parent, TRUE);
    SetForegroundWindow(parent);

    if (ctx.accepted && !ctx.has_conflict) {
        WCHAR base_w[1100];
        if (utf8_to_wide_ext(g_tabs[g_tab_cur].path, base_w, ARRAYSIZE(base_w))) {
            size_t bl = wcslen(base_w);
            int renamed = 0, failed = 0;
            for (int i = 0; i < ctx.count; ++i) {
                if (_stricmp(ctx.old_names[i], ctx.new_names[i]) == 0) continue;
                WCHAR wo[1400], wn[1400], old_c[400], new_c[400];
                int lo = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ctx.old_names[i], -1, old_c, ARRAYSIZE(old_c));
                int ln = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ctx.new_names[i], -1, new_c, ARRAYSIZE(new_c));
                if (lo <= 1 || ln <= 1 || (ln - 1) > 255) { failed++; continue; }
                int no_w = _snwprintf(wo, ARRAYSIZE(wo), L"%ls%ls%ls", base_w, (bl && base_w[bl - 1] == L'\\') ? L"" : L"\\", old_c);
                int nn_w = _snwprintf(wn, ARRAYSIZE(wn), L"%ls%ls%ls", base_w, (bl && base_w[bl - 1] == L'\\') ? L"" : L"\\", new_c);
                if (no_w <= 0 || no_w >= (int)ARRAYSIZE(wo) || nn_w <= 0 || nn_w >= (int)ARRAYSIZE(wn)) { failed++; continue; }
                if (wb_extend(wo, ARRAYSIZE(wo)) && wb_extend(wn, ARRAYSIZE(wn)) && record_rename(wo, wn)) renamed++;
                else failed++;
            }
            fm_load_dir(g_tabs[g_tab_cur].path);
            snprintf(g_status, sizeof(g_status), "Bulk rename: %d renamed%s%d failed.", renamed, failed ? ", " : " (", failed);
            if (!failed) snprintf(g_status, sizeof(g_status), "Bulk renamed %d items (Ctrl+Z to undo).", renamed);
            InvalidateRect(parent, NULL, FALSE);
        }
    }
    free(ctx.old_names);
    free(ctx.new_names);
    free(ctx.conflicts);
}

#endif
