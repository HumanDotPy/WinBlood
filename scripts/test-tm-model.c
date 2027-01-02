#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include "../zrq_gov_tray/c/tm_model.c"
#include <assert.h>

static ZrqFullFrame frame0;
static ZrqProcInfo procs[6];
static TmViewModel model;

static int find_pid(const TmViewModel* m, uint32_t pid, uint32_t create_time) {
    for (int i = 0; i < m->row_count; ++i) {
        const TmViewRow* r = &m->rows[i];
        if (r->kind == TM_ROW_SECTION || r->proc_idx < 0) continue;
        if (procs[r->proc_idx].pid == pid && procs[r->proc_idx].create_time == create_time) return i;
    }
    return -1;
}

static void check_selection_is_none_or_pid(uint32_t pid, uint32_t create_time) {
    if (model.selected_row < 0) { assert(!model.has_selection); return; }
    assert(model.has_selection && model.selected_row < model.row_count);
    const TmViewRow* r = &model.rows[model.selected_row];
    if (r->kind == TM_ROW_SECTION) { fprintf(stderr, "selection landed on a section\n"); abort(); }
    if (r->proc_idx < 0 || procs[r->proc_idx].pid != pid || procs[r->proc_idx].create_time != create_time) {
        fprintf(stderr, "selection retargeted: wanted PID %u create %llu, got proc_idx %d row %d\n",
            pid, (unsigned long long)create_time, r->proc_idx, model.selected_row);
        abort();
    }
}

static void init_process(int i, uint32_t pid, uint32_t ppid, const char* name, const char* app, const char* exe, uint32_t cpu, uint64_t mem, uint64_t created) {
    memset(&procs[i], 0, sizeof(procs[i]));
    procs[i].pid = pid; procs[i].ppid = ppid; procs[i].cpu_permille = cpu;
    procs[i].priv_ws_bytes = mem; procs[i].priv_bytes = mem; procs[i].ws_bytes = mem;
    procs[i].create_time = created; procs[i].threads = 4; procs[i].handles = 20;
    strcpy(procs[i].name, name); strcpy(procs[i].app_name, app); strcpy(procs[i].exe_path, exe);
}

static void test_selection_identity(void) {
    tm_model_init(&model);
    init_process(0, 300, 100, "msedge.exe", "Microsoft Edge", "C:\\Apps\\msedge.exe", 200, 500ULL<<20, 1000);
    init_process(1, 301, 300, "msedge.exe", "Microsoft Edge", "C:\\Apps\\msedge.exe", 400, 300ULL<<20, 1001);
    init_process(2, 200, 100, "notepad.exe", "Notepad", "C:\\Windows\\notepad.exe", 100, 100ULL<<20, 2000);
    init_process(3, 400, 100, "svchost.exe", "", "C:\\Windows\\System32\\svchost.exe", 300, 50ULL<<20, 3000);
    init_process(4, 500, 100, "cmd.exe", "Command Prompt", "C:\\Windows\\System32\\cmd.exe", 50, 20ULL<<20, 4000);
    init_process(5, 600, 100, "idle.exe", "Idle Fixture", "C:\\Apps\\idle.exe", 0, 0, 5000);
    strcpy(procs[3].services, "Dnscache");
    procs[0].proc_flags = ZRQ_PFLAG_HAS_WINDOW; procs[2].proc_flags = ZRQ_PFLAG_HAS_WINDOW;
    procs[4].proc_flags = ZRQ_PFLAG_HAS_WINDOW; procs[5].proc_flags = ZRQ_PFLAG_HAS_WINDOW;
    memset(&frame0, 0, sizeof(frame0));
    tm_model_rebuild(&model, &frame0, procs, 6);
    assert(!model.has_selection && model.selected_row == -1);

    // Apps: group selection survives every live sort column without changing identity.
    int edge = -1;
    for (int i = 0; i < model.row_count; ++i) if (model.rows[i].kind == TM_ROW_GROUP && strstr(model.groups[model.rows[i].group_idx].display_name, "Edge")) edge = i;
    assert(edge >= 0);
    tm_model_select_row(&model, edge, procs);
    assert(model.has_selection && model.sel_is_group && strcmp(model.sel_group_key, "c:\\apps\\msedge.exe") == 0);
    for (int col = 0; col <= TM_COL_TCP_CONN; ++col) {
        model.sort_col = col; model.sort_desc = (col & 1);
        tm_model_rebuild(&model, &frame0, procs, 6);
        assert(model.has_selection && model.selected_row >= 0 && model.rows[model.selected_row].kind == TM_ROW_GROUP);
        assert(strcmp(model.groups[model.rows[model.selected_row].group_idx].group_key, "c:\\apps\\msedge.exe") == 0);
    }

    // Incompatible view change: group identity cannot target a Details process row.
    model.view_mode = TM_VIEW_DETAILS; model.sort_col = TM_COL_CPU; model.sort_desc = 1;
    tm_model_rebuild(&model, &frame0, procs, 6);
    assert(!model.has_selection && model.selected_row == -1);

    // Details: a concrete process survives sorting by every column and filtering that keeps it.
    int note = find_pid(&model, 200, 2000);
    assert(note >= 0 && model.rows[note].kind == TM_ROW_PROC);
    tm_model_select_row(&model, note, procs);
    for (int col = 0; col <= TM_COL_TCP_CONN; ++col) {
        model.sort_col = col; model.sort_desc = !(col & 1);
        tm_model_rebuild(&model, &frame0, procs, 6);
        check_selection_is_none_or_pid(200, 2000);
        assert(model.has_selection && model.selected_row == find_pid(&model, 200, 2000));
    }
    strcpy(model.filter, "note");
    tm_model_rebuild(&model, &frame0, procs, 6);
    assert(model.has_selection && model.selected_row >= 0 && procs[model.rows[model.selected_row].proc_idx].pid == 200);

    // Filtering out the selected row must clear it, never reuse the old index.
    strcpy(model.filter, "svc");
    tm_model_rebuild(&model, &frame0, procs, 6);
    assert(!model.has_selection && model.selected_row == -1);
    strcpy(model.filter, "");
    tm_model_rebuild(&model, &frame0, procs, 6);
    assert(!model.has_selection && model.selected_row == -1);

    // PID reuse with a different create time is a different process identity.
    int cmd = find_pid(&model, 500, 4000);
    assert(cmd >= 0);
    tm_model_select_row(&model, cmd, procs);
    procs[4].create_time = 4999;
    tm_model_rebuild(&model, &frame0, procs, 6);
    assert(!model.has_selection && model.selected_row == -1);
    procs[4].create_time = 4000;

    // Tree: process identity holds across live rebuilds, and filtered-out clears.
    model.view_mode = TM_VIEW_TREE;
    tm_model_rebuild(&model, &frame0, procs, 6);
    int tree_note = find_pid(&model, 200, 2000);
    assert(tree_note >= 0);
    tm_model_select_row(&model, tree_note, procs);
    tm_model_rebuild(&model, &frame0, procs, 6);
    check_selection_is_none_or_pid(200, 2000);
    assert(model.has_selection && model.selected_row == find_pid(&model, 200, 2000));
    strcpy(model.filter, "svc");
    tm_model_rebuild(&model, &frame0, procs, 6);
    assert(!model.has_selection && model.selected_row == -1);
    strcpy(model.filter, "");
    model.view_mode = TM_VIEW_APPS;
    tm_model_rebuild(&model, &frame0, procs, 6);
    assert(!model.has_selection && model.selected_row == -1);
    puts("task-manager selection identity: PASS (view/filter/PID-reuse cannot retarget an action)");
}

static int text_width(HDC dc, HFONT font, const char* s) {
    HGDIOBJ old = SelectObject(dc, font);
    WCHAR w[128]; int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 128) - 1;
    SIZE size = {0,0}; GetTextExtentPoint32W(dc, w, n, &size);
    SelectObject(dc, old);
    return size.cx;
}

static void test_header_fit(void) {
    HDC dc = CreateCompatibleDC(NULL); assert(dc);
    HFONT smallFont = CreateFontW(-12,0,0,0,FW_NORMAL,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
    HFONT total = CreateFontW(-18,0,0,0,FW_SEMIBOLD,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
    HFONT bold = CreateFontW(-14,0,0,0,FW_SEMIBOLD,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
    ZrqFullFrame f; memset(&f, 0, sizeof(f));
    f.core_count = 8; f.cpu_total_permille = 399; f.disk_active_permille = 15; f.net_rx_kbs = 13;
    f.sys.ram_total_mb = 32768; f.sys.ram_avail_mb = 14746;
    f.gpu_pdh_state = ZRQ_GPU_STATE_OK; f.gpu_wddm_permille = 460;
    f.sys.gpu_vram_total_mb = 8192; f.sys.gpu_vram_used_mb = 4096; f.etw_providers = 3;
    tm_model_init(&model);
    int widths[] = {1060, 1104, 1184, 1360, 1600};
    for (int mode = TM_VIEW_APPS; mode <= TM_VIEW_TREE; ++mode) {
        model.view_mode = mode; model.sort_col = TM_COL_NET; model.sort_desc = 1;
        for (unsigned wi = 0; wi < sizeof(widths)/sizeof(widths[0]); ++wi) {
            int W = widths[wi];
            tm_model_compute_columns(&model, &f, W, 96);
            assert(model.col_count >= (mode == TM_VIEW_APPS ? 6 : 9) && model.col_count <= TM_MAX_COLS);
            for (int i = 0; i < model.col_count; ++i) {
                TmColSpec* c = &model.cols[i];
                assert(c->w > 0);
                if (i) assert(c->x >= model.cols[i-1].x + model.cols[i-1].w);
                assert(c->x + c->w <= W);
                if (c->col_id == TM_COL_NAME) {
                    assert(text_width(dc, bold, c->label) <= c->w - 8);
                } else {
                    if (c->total_str[0]) {
                        char shown[64]; snprintf(shown, sizeof(shown), "%s", c->total_str);
                        int tw = text_width(dc, total, shown);
                        if (tw > c->w - 4) { fprintf(stderr, "clipped total mode %d width %d col %s (%s): %d > %d\n", mode, W, c->label, shown, tw, c->w - 4); abort(); }
                    }
                    char label[64]; snprintf(label, sizeof(label), "%s %s", c->label, model.sort_desc ? "v" : "^");
                    int lw = text_width(dc, smallFont, label);
                    if (lw > c->w - 4) { fprintf(stderr, "clipped label mode %d width %d col %s: %d > %d\n", mode, W, label, lw, c->w - 4); abort(); }
                }
            }
            // Ordinary Details width must retain readable Network and hide optional GPU Mem rather than squeeze headers.
            if (mode == TM_VIEW_DETAILS && W <= 1104) {
                int has_gpu_mem = 0;
                for (int i = 0; i < model.col_count; ++i) {
                    if (model.cols[i].col_id == TM_COL_GPU_MEM) has_gpu_mem = 1;
                    if (model.cols[i].col_id == TM_COL_NET) assert(model.cols[i].w >= 118);
                }
                assert(!has_gpu_mem);
            }
        }
    }
    DeleteObject(smallFont); DeleteObject(total); DeleteObject(bold); DeleteDC(dc);
    puts("task-manager responsive headers: PASS (all headers/totals fit at 1060..1600px)");
}

int main(void) {
    test_selection_identity();
    test_header_fit();
    return 0;
}
