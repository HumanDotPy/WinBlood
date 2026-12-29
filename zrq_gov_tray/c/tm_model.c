#define _CRT_SECURE_NO_WARNINGS
#include "tm_model.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static void to_lower_copy(const char* src, char* dst, size_t cap) {
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; ++i) {
        char c = src[i];
        dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    dst[i] = '\0';
}

static int ci_contains_s(const char* hay, const char* needle_lo) {
    if (!needle_lo || !needle_lo[0]) return 1;
    if (!hay || !hay[0]) return 0;
    char hlo[320];
    to_lower_copy(hay, hlo, sizeof(hlo));
    return strstr(hlo, needle_lo) != NULL;
}

static inline int scale_px(int px, int dpi) {
    return (px * dpi + 48) / 96;
}

void tm_fmt_bytes(uint64_t bytes, char* out, size_t cap) {
    double mb = (double)bytes / (1024.0 * 1024.0);
    if (mb >= 1024.0) snprintf(out, cap, "%.2f GB", mb / 1024.0);
    else if (mb >= 100.0) snprintf(out, cap, "%.0f MB", mb);
    else if (mb >= 1.0) snprintf(out, cap, "%.1f MB", mb);
    else if (bytes >= 1024ULL) snprintf(out, cap, "%.0f KB", (double)bytes / 1024.0);
    else snprintf(out, cap, "0.0 MB");
}

void tm_fmt_kbs_rate(uint64_t kbs, char* out, size_t cap) {
    if (kbs == 0) { snprintf(out, cap, "0 MB/s"); return; }
    double mbs = (double)kbs / 1024.0;
    if (mbs >= 100.0) snprintf(out, cap, "%.0f MB/s", mbs);
    else if (mbs >= 0.1) snprintf(out, cap, "%.1f MB/s", mbs);
    else snprintf(out, cap, "%llu KB/s", (unsigned long long)kbs);
}

void tm_fmt_bps_mbs(uint64_t bps, char* out, size_t cap) {
    if (bps == 0) { snprintf(out, cap, "0.0 MB/s"); return; }
    double mbs = (double)bps / (1024.0 * 1024.0);
    if (mbs >= 100.0) snprintf(out, cap, "%.0f MB/s", mbs);
    else if (mbs >= 0.1) snprintf(out, cap, "%.1f MB/s", mbs);
    else {
        uint64_t kbs = (bps + 512ULL) / 1024ULL;
        if (kbs == 0) kbs = 1;
        snprintf(out, cap, "%llu KB/s", (unsigned long long)kbs);
    }
}

void tm_fmt_net_mbps(uint64_t kbs, char* out, size_t cap) {
    double mbps = ((double)kbs * 8.0) / 1024.0;
    if (mbps >= 100.0) snprintf(out, cap, "%.0f Mbps", mbps);
    else if (mbps >= 0.1) snprintf(out, cap, "%.1f Mbps", mbps);
    else snprintf(out, cap, "0 Mbps");
}

void tm_fmt_bps_mbps(uint64_t bps, char* out, size_t cap) {
    if (bps == 0) { snprintf(out, cap, "0.0 Mbps"); return; }
    double mbps = ((double)bps * 8.0) / 1000000.0;
    if (mbps >= 100.0) snprintf(out, cap, "%.0f Mbps", mbps);
    else if (mbps >= 0.1) snprintf(out, cap, "%.1f Mbps", mbps);
    else {
        uint64_t kbps = (bps * 8ULL + 500ULL) / 1000ULL;
        if (kbps == 0) kbps = 1;
        snprintf(out, cap, "%llu Kbps", (unsigned long long)kbps);
    }
}

void tm_model_init(TmViewModel* m) {
    memset(m, 0, sizeof(*m));
    m->view_mode = TM_VIEW_APPS;
    m->sort_col = TM_COL_CPU;
    m->sort_desc = 1;
    m->show_gpu_mem_col = 0;
    m->show_commit_col = 0;
    m->show_thr_hnd_cols = 0;
    m->selected_row = -1;
}

static int is_group_expanded(const TmViewModel* m, const char* key) {
    for (int i = 0; i < m->expanded_count; ++i) {
        if (strcmp(m->expanded_keys[i], key) == 0) return 1;
    }
    return 0;
}

static void set_group_expanded(TmViewModel* m, const char* key, int expanded) {
    for (int i = 0; i < m->expanded_count; ++i) {
        if (strcmp(m->expanded_keys[i], key) == 0) {
            if (!expanded) {
                for (int j = i + 1; j < m->expanded_count; ++j) {
                    memcpy(m->expanded_keys[j - 1], m->expanded_keys[j], sizeof(m->expanded_keys[0]));
                }
                m->expanded_count--;
            }
            return;
        }
    }
    if (expanded && m->expanded_count < TM_MAX_EXPANDED) {
        snprintf(m->expanded_keys[m->expanded_count++], sizeof(m->expanded_keys[0]), "%s", key);
    }
}

void tm_model_toggle_expand(TmViewModel* m, int row_idx) {
    if (row_idx < 0 || row_idx >= m->row_count) return;
    if (m->rows[row_idx].kind != TM_ROW_GROUP) return;
    const TmAppGroup* g = &m->groups[m->rows[row_idx].group_idx];
    if (g->child_count <= 1) return;
    set_group_expanded(m, g->group_key, !g->is_expanded);
}

void tm_model_select_row(TmViewModel* m, int row_idx, const ZrqProcInfo* procs) {
    if (row_idx < 0 || row_idx >= m->row_count) return;
    if (m->rows[row_idx].kind == TM_ROW_SECTION) return;
    m->selected_row = row_idx;
    m->has_selection = 1;
    const TmViewRow* r = &m->rows[row_idx];
    if (r->kind == TM_ROW_GROUP) {
        const TmAppGroup* g = &m->groups[r->group_idx];
        m->sel_is_group = 1;
        snprintf(m->sel_group_key, sizeof(m->sel_group_key), "%s", g->group_key);
        if (r->proc_idx >= 0) {
            m->sel_pid = procs[r->proc_idx].pid;
            m->sel_create_time = procs[r->proc_idx].create_time;
        } else {
            m->sel_pid = 0; m->sel_create_time = 0;
        }
    } else if (r->proc_idx >= 0) {
        m->sel_is_group = 0;
        m->sel_pid = procs[r->proc_idx].pid;
        m->sel_create_time = procs[r->proc_idx].create_time;
        m->sel_group_key[0] = '\0';
    }
}

static void clear_selection(TmViewModel* m) {
    m->selected_row = -1;
    m->has_selection = 0;
    m->sel_is_group = 0;
    m->sel_group_key[0] = '\0';
    m->sel_pid = 0;
    m->sel_create_time = 0;
}

void tm_model_click_sort(TmViewModel* m, int col_id) {
    if (m->view_mode == TM_VIEW_TREE) m->view_mode = TM_VIEW_APPS;
    if (m->sort_col == col_id) m->sort_desc = !m->sort_desc;
    else {
        m->sort_col = col_id;
        m->sort_desc = (col_id == TM_COL_NAME || col_id == TM_COL_PID) ? 0 : 1;
    }
}

// ============================================================================
// Sorting Comparators (Groups, Group Children, Flat Details Procs)
// ============================================================================

static const TmViewModel* g_sort_model = NULL;
static const ZrqProcInfo* g_sort_procs = NULL;
static int g_sort_gpu_ready = 0;
static int g_sort_etw_ready = 0;

static int cmp_u64_val(uint64_t a, uint64_t b) { return (a > b) - (a < b); }

static int cmp_group_idx(const void* a, const void* b) {
    const TmAppGroup* ga = &g_sort_model->groups[*(const int*)a];
    const TmAppGroup* gb = &g_sort_model->groups[*(const int*)b];
    int col = g_sort_model->sort_col;
    int cmp = 0;
    switch (col) {
        case TM_COL_NAME:     cmp = _stricmp(ga->display_name, gb->display_name); break;
        case TM_COL_CPU:      cmp = cmp_u64_val(ga->cpu_permille, gb->cpu_permille); break;
        case TM_COL_MEM:      cmp = cmp_u64_val(ga->mem_priv_ws, gb->mem_priv_ws); break;
        case TM_COL_DISK:     cmp = (g_sort_etw_ready&1) ? cmp_u64_val(ga->disk_r_bps + ga->disk_w_bps, gb->disk_r_bps + gb->disk_w_bps) : 0; break;
        case TM_COL_NET:      cmp = (g_sort_etw_ready&2) ? cmp_u64_val(ga->net_tx_bps + ga->net_rx_bps, gb->net_tx_bps + gb->net_rx_bps) : 0; break;
        case TM_COL_GPU:      cmp = g_sort_gpu_ready ? cmp_u64_val(ga->gpu_util_permille, gb->gpu_util_permille) : 0; break;
        case TM_COL_GPU_MEM:  cmp = cmp_u64_val(ga->gpu_vram_bytes, gb->gpu_vram_bytes); break;
        case TM_COL_COMMIT:   cmp = cmp_u64_val(ga->mem_commit, gb->mem_commit); break;
        case TM_COL_WS:       cmp = cmp_u64_val(ga->mem_ws, gb->mem_ws); break;
        case TM_COL_THREADS:  cmp = cmp_u64_val(ga->threads, gb->threads); break;
        case TM_COL_HANDLES:  cmp = cmp_u64_val(ga->handles, gb->handles); break;
        case TM_COL_PROC_IO:  cmp = cmp_u64_val(ga->proc_io_kbs, gb->proc_io_kbs); break;
        case TM_COL_TCP_CONN: cmp = cmp_u64_val(ga->tcp_conns, gb->tcp_conns); break;
        default: break;
    }
    // Deterministic tie-breaker: Active Private Working Set, then name (never jitter on missing GPU/ETW!)
    if (cmp == 0) cmp = cmp_u64_val(ga->mem_priv_ws, gb->mem_priv_ws);
    if (cmp == 0) cmp = -_stricmp(ga->display_name, gb->display_name);
    return g_sort_model->sort_desc ? -cmp : cmp;
}

static int cmp_proc_idx(const void* a, const void* b) {
    const ZrqProcInfo* pa = &g_sort_procs[*(const int*)a];
    const ZrqProcInfo* pb = &g_sort_procs[*(const int*)b];
    int col = g_sort_model->sort_col;
    int cmp = 0;
    switch (col) {
        case TM_COL_NAME:     cmp = _stricmp(pa->app_name[0] ? pa->app_name : pa->name, pb->app_name[0] ? pb->app_name : pb->name); break;
        case TM_COL_PID:      cmp = cmp_u64_val(pa->pid, pb->pid); break;
        case TM_COL_CPU:      cmp = cmp_u64_val(pa->cpu_permille, pb->cpu_permille); break;
        case TM_COL_MEM:      cmp = cmp_u64_val(pa->priv_ws_bytes, pb->priv_ws_bytes); break;
        case TM_COL_DISK:     cmp = (g_sort_etw_ready&1) ? cmp_u64_val(pa->disk_r_bps + pa->disk_w_bps, pb->disk_r_bps + pb->disk_w_bps) : 0; break;
        case TM_COL_NET:      cmp = (g_sort_etw_ready&2) ? cmp_u64_val(pa->net_tx_bps + pa->net_rx_bps, pb->net_tx_bps + pb->net_rx_bps) : 0; break;
        case TM_COL_GPU:      cmp = g_sort_gpu_ready ? cmp_u64_val(pa->gpu_util_permille, pb->gpu_util_permille) : 0; break;
        case TM_COL_GPU_MEM:  cmp = cmp_u64_val(pa->gpu_vram_bytes, pb->gpu_vram_bytes); break;
        case TM_COL_COMMIT:   cmp = cmp_u64_val(pa->priv_bytes, pb->priv_bytes); break;
        case TM_COL_WS:       cmp = cmp_u64_val(pa->ws_bytes, pb->ws_bytes); break;
        case TM_COL_THREADS:  cmp = cmp_u64_val(pa->threads, pb->threads); break;
        case TM_COL_HANDLES:  cmp = cmp_u64_val(pa->handles, pb->handles); break;
        case TM_COL_PROC_IO:  cmp = cmp_u64_val(pa->io_read_kbs + pa->io_write_kbs, pb->io_read_kbs + pb->io_write_kbs); break;
        case TM_COL_TCP_CONN: cmp = cmp_u64_val(pa->tcp_conns, pb->tcp_conns); break;
        default: break;
    }
    if (cmp == 0) cmp = cmp_u64_val(pa->priv_ws_bytes, pb->priv_ws_bytes);
    if (cmp == 0) cmp = cmp_u64_val(pa->pid, pb->pid);
    return g_sort_model->sort_desc ? -cmp : cmp;
}

static int proc_matches_filter(const ZrqProcInfo* p, const char* flo) {
    if (!flo || !flo[0]) return 1;
    if (ci_contains_s(p->services,flo)||ci_contains_s(p->app_name, flo) || ci_contains_s(p->name, flo) ||
        ci_contains_s(p->win_title, flo) || ci_contains_s(p->exe_path, flo)) return 1;
    char pid_s[24]; snprintf(pid_s, sizeof(pid_s), "%u", p->pid);
    return strstr(pid_s, flo) != NULL;
}

// Compute exact multi-engine group GPU %: sum children on the SAME (adapter, engine) first (<=100%),
// then take MAX across independent engines (prevents double-counting 3D + Copy while summing helpers on 3D!)
static void compute_group_gpu_multi_engine(TmAppGroup* g, const int* child_indices, const ZrqProcInfo* procs, const ZrqFullFrame* frame) {
    if (!frame || frame->gpu_pdh_state != ZRQ_GPU_STATE_OK || frame->gpu_tuple_count == 0) {
        g->gpu_util_permille = 0;
        g->gpu_adapter_idx = 255;
        g->gpu_eng_name[0] = '\0';
        return;
    }
    typedef struct { uint16_t eng_key; uint8_t adapter_idx; uint32_t sum_pm; char eng_name[20]; } GEng;
    GEng ge[32];
    int ge_cnt = 0;

    for (uint32_t t = 0; t < frame->gpu_tuple_count; ++t) {
        const ZrqGpuPidEng* tup = &frame->gpu_tuples[t];
        int in_group = 0;
        for (uint32_t c = 0; c < g->child_count; ++c) {
            if (procs[child_indices[c]].pid == tup->pid) { in_group = 1; break; }
        }
        if (!in_group) continue;
        int found = -1;
        for (int k = 0; k < ge_cnt; ++k) {
            if (ge[k].eng_key == tup->eng_key) { found = k; break; }
        }
        if (found < 0 && ge_cnt < 32) {
            found = ge_cnt++;
            ge[found].eng_key = tup->eng_key;
            ge[found].adapter_idx = tup->adapter_idx;
            ge[found].sum_pm = 0;
            snprintf(ge[found].eng_name, sizeof(ge[found].eng_name), "%s", tup->eng_name);
        }
        if (found >= 0) {
            ge[found].sum_pm += tup->util_permille;
            if (ge[found].sum_pm > 1000) ge[found].sum_pm = 1000;
        }
    }

    uint32_t best_pm = 0;
    uint8_t best_ad = 255;
    const char* best_eng = "";
    for (int k = 0; k < ge_cnt; ++k) {
        if (ge[k].sum_pm > best_pm) {
            best_pm = ge[k].sum_pm;
            best_ad = ge[k].adapter_idx;
            best_eng = ge[k].eng_name;
        }
    }
    g->gpu_util_permille = best_pm;
    g->gpu_adapter_idx = best_ad;
    snprintf(g->gpu_eng_name, sizeof(g->gpu_eng_name), "%s", best_eng);
}

static void dfs_tree_build(TmViewModel* m, const ZrqProcInfo* procs, int proc_cnt, int idx, int depth, uint8_t* vis, const char* flo) {
    if (vis[idx] || m->row_count >= TM_MAX_ROWS || depth > 12) return;
    vis[idx] = 1;
    if (proc_matches_filter(&procs[idx], flo)) {
        TmViewRow* r = &m->rows[m->row_count++];
        memset(r, 0, sizeof(*r));
        r->kind = TM_ROW_PROC;
        r->depth = (uint8_t)depth;
        r->proc_idx = idx;
    }
    uint32_t my_pid = procs[idx].pid;
    if (my_pid == 0) return;
    for (int i = 0; i < proc_cnt; ++i) {
        if (!vis[i] && procs[i].ppid == my_pid && procs[i].pid != my_pid) {
            dfs_tree_build(m, procs, proc_cnt, i, depth + 1, vis, flo);
        }
    }
}

void tm_model_rebuild(TmViewModel* m, const ZrqFullFrame* frame, const ZrqProcInfo* procs, int proc_cnt) {
    char flo[128];
    to_lower_copy(m->filter, flo, sizeof(flo));
    m->group_count = 0;
    m->row_count = 0;
    m->app_group_count = 0;
    m->bg_group_count = 0;

    g_sort_model = m;
    g_sort_procs = procs;
    g_sort_gpu_ready = (frame && frame->gpu_pdh_state == ZRQ_GPU_STATE_OK) ? 1 : 0;
    g_sort_etw_ready=frame?frame->etw_providers:0;

    if (m->view_mode == TM_VIEW_APPS) {
        // Group by image path. Resolve embedded browser children to the owning image.
        int proc_to_group[ZRQ_MAX_PROCS];
        for (int i = 0; i < proc_cnt; ++i) proc_to_group[i] = -1;

        for (int i = 0; i < proc_cnt; ++i) {
            const ZrqProcInfo* p = &procs[i];
            if (p->pid == 0) continue; // Hide System Idle Process in consumer Apps view (still in Details/Tree!)
            if (!proc_matches_filter(p, flo)) continue;

            const ZrqProcInfo *host=p;
            for(int hop=0;hop<12&&!_stricmp(host->name,"msedgewebview2.exe");hop++) {
                int parent=0;
                while(parent<proc_cnt&&procs[parent].pid!=host->ppid) parent++;
                if(parent==proc_cnt||!host->ppid||procs[parent].create_time>host->create_time) break;
                host=&procs[parent];
            }
            const char *disp=host->app_name[0]?host->app_name:host->name;
            char gkey[272],service[128];
            if(!_stricmp(host->name,"svchost.exe")) {
                if(host->services[0]) snprintf(service,sizeof(service),"Service Host · %s",host->services);
                else snprintf(service,sizeof(service),"Service Host · PID %u",host->pid);
                disp=service;
            }
            if(disp==service||!host->exe_path[0]) snprintf(gkey,sizeof(gkey),"pid:%u",host->pid);
            else to_lower_copy(host->exe_path,gkey,sizeof(gkey));

            int gidx = -1;
            for (int g = 0; g < m->group_count; ++g) {
                if (strcmp(m->groups[g].group_key, gkey) == 0) { gidx = g; break; }
            }
            if (gidx < 0) {
                if (m->group_count >= TM_MAX_GROUPS) continue;
                gidx = m->group_count++;
                TmAppGroup* ng = &m->groups[gidx];
                memset(ng, 0, sizeof(*ng));
                snprintf(ng->group_key, sizeof(ng->group_key), "%s", gkey);
                snprintf(ng->display_name, sizeof(ng->display_name), "%s", disp);
                ng->flags = ZRQ_PFLAG_PROTECTED; // cleared if ANY child is non-protected
                ng->gpu_adapter_idx = 255;
                ng->is_expanded = (uint8_t)is_group_expanded(m, gkey);
            }
            TmAppGroup* gr = &m->groups[gidx];
            if (gr->exe_path[0] == '\0' && host->exe_path[0] != '\0') {
                snprintf(gr->exe_path, sizeof(gr->exe_path), "%s", host->exe_path);
            }
            gr->cpu_permille += p->cpu_permille;
            if (gr->cpu_permille > 1000) gr->cpu_permille = 1000;
            gr->mem_priv_ws += p->priv_ws_bytes;
            gr->mem_commit += p->priv_bytes;
            gr->mem_ws += p->ws_bytes;
            gr->proc_io_kbs += (p->io_read_kbs + p->io_write_kbs);
            gr->disk_r_bps += p->disk_r_bps;
            gr->disk_w_bps += p->disk_w_bps;
            gr->disk_paging_bps += p->disk_paging_bps;
            for (uint8_t di = 0; di < p->disk_io_cnt && di < 4; ++di) {
                uint8_t dn = p->disk_io[di].disk_num;
                uint64_t rb = p->disk_io[di].read_bps, wb = p->disk_io[di].write_bps;
                if (rb == 0 && wb == 0) continue;
                int found = -1;
                for (uint8_t gi = 0; gi < gr->disk_io_cnt; ++gi) {
                    if (gr->disk_io[gi].disk_num == dn) { found = (int)gi; break; }
                }
                if (found >= 0) {
                    gr->disk_io[found].read_bps += rb;
                    gr->disk_io[found].write_bps += wb;
                } else if (gr->disk_io_cnt < 4) {
                    gr->disk_io[gr->disk_io_cnt].disk_num = dn;
                    gr->disk_io[gr->disk_io_cnt].read_bps = rb;
                    gr->disk_io[gr->disk_io_cnt].write_bps = wb;
                    gr->disk_io_cnt++;
                }
            }
            gr->net_tx_bps += p->net_tx_bps;
            gr->net_rx_bps += p->net_rx_bps;
            gr->net_lo_bps += p->net_lo_bps;
            gr->net_tcp_bps += p->net_tcp_bps;
            gr->net_udp_bps += p->net_udp_bps;
            gr->tcp_conns += p->tcp_conns;
            gr->gpu_vram_bytes += p->gpu_vram_bytes;
            gr->gpu_shared_bytes += p->gpu_shared_bytes;
            gr->threads += p->threads;
            gr->handles += p->handles;
            if (p->proc_flags & ZRQ_PFLAG_HAS_WINDOW) gr->flags |= ZRQ_PFLAG_HAS_WINDOW;
            if (p->proc_flags & ZRQ_PFLAG_ECO_MODE) gr->flags |= ZRQ_PFLAG_ECO_MODE;
            if (!(p->proc_flags & ZRQ_PFLAG_PROTECTED)) gr->flags &= ~ZRQ_PFLAG_PROTECTED;
            gr->child_count++;
            proc_to_group[i] = gidx;
        }

        // 2. Pack contiguous child index arrays + compute exact multi-engine group GPU %
        uint32_t cur_off = 0;
        for (int g = 0; g < m->group_count; ++g) {
            m->groups[g].first_child_idx = cur_off;
            cur_off += m->groups[g].child_count;
            m->groups[g].child_count = 0; // re-count while filling
            if (m->groups[g].flags & ZRQ_PFLAG_HAS_WINDOW) m->app_group_count++;
            else m->bg_group_count++;
        }
        for (int i = 0; i < proc_cnt; ++i) {
            int g = proc_to_group[i];
            if (g < 0) continue;
            uint32_t dst = m->groups[g].first_child_idx + m->groups[g].child_count++;
            if (dst < ZRQ_MAX_PROCS) m->group_children[dst] = i;
        }
        for (int g = 0; g < m->group_count; ++g) {
            TmAppGroup* gr = &m->groups[g];
            int* ch = &m->group_children[gr->first_child_idx];
            if (gr->child_count > 1) qsort(ch, gr->child_count, sizeof(int), cmp_proc_idx);
            compute_group_gpu_multi_engine(gr, ch, procs, frame);
        }

        // 3. Emit sorted rows (Name sort splits cleanly into Apps vs Background; Metric sort puts true top hogs #1!)
        int order[TM_MAX_GROUPS];
        for (int g = 0; g < m->group_count; ++g) order[g] = g;
        if (m->group_count > 1) qsort(order, (size_t)m->group_count, sizeof(int), cmp_group_idx);

        for (int pass = 0; pass < 2; ++pass) {
            {
                int sec_cnt = (pass == 0) ? m->app_group_count : m->bg_group_count;
                if (sec_cnt == 0) continue;
                if (m->row_count < TM_MAX_ROWS) {
                    TmViewRow* sr = &m->rows[m->row_count++];
                    memset(sr, 0, sizeof(*sr));
                    sr->kind = TM_ROW_SECTION;
                    sr->proc_idx = -1;
                    snprintf(sr->section_label, sizeof(sr->section_label),
                        pass == 0 ? "Apps (%d)" : "Background processes (%d)", sec_cnt);
                }
            }
            for (int k = 0; k < m->group_count && m->row_count < TM_MAX_ROWS; ++k) {
                int g = order[k];
                const TmAppGroup* gr = &m->groups[g];
                int is_app = (gr->flags & ZRQ_PFLAG_HAS_WINDOW) != 0;
                if (((pass == 0 && !is_app) || (pass == 1 && is_app))) continue;

                TmViewRow* r = &m->rows[m->row_count++];
                memset(r, 0, sizeof(*r));
                r->kind = TM_ROW_GROUP;
                r->group_idx = (uint16_t)g;
                r->proc_idx = (gr->child_count > 0) ? m->group_children[gr->first_child_idx] : -1;

                if (gr->is_expanded && gr->child_count > 1) {
                    for (uint32_t c = 0; c < gr->child_count && m->row_count < TM_MAX_ROWS; ++c) {
                        TmViewRow* cr = &m->rows[m->row_count++];
                        memset(cr, 0, sizeof(*cr));
                        cr->kind = TM_ROW_CHILD;
                        cr->depth = 1;
                        cr->group_idx = (uint16_t)g;
                        cr->proc_idx = m->group_children[gr->first_child_idx + c];
                    }
                }
            }
        }
    } else if (m->view_mode == TM_VIEW_DETAILS) {
        int order[ZRQ_MAX_PROCS];
        int cnt = 0;
        for (int i = 0; i < proc_cnt; ++i) {
            if (proc_matches_filter(&procs[i], flo)) order[cnt++] = i;
        }
        if (cnt > 1) qsort(order, (size_t)cnt, sizeof(int), cmp_proc_idx);
        for (int i = 0; i < cnt && m->row_count < TM_MAX_ROWS; ++i) {
            TmViewRow* r = &m->rows[m->row_count++];
            memset(r, 0, sizeof(*r));
            r->kind = TM_ROW_PROC;
            r->proc_idx = order[i];
        }
    } else {
        uint8_t vis[ZRQ_MAX_PROCS];
        memset(vis, 0, sizeof(vis));
        for (int i = 0; i < proc_cnt; ++i) {
            uint32_t pp = procs[i].ppid;
            int has_parent = 0;
            if (pp > 0 && pp != procs[i].pid) {
                for (int j = 0; j < proc_cnt; ++j) if (procs[j].pid == pp) { has_parent = 1; break; }
            }
            if (!has_parent) dfs_tree_build(m, procs, proc_cnt, i, 0, vis, flo);
        }
        for (int i = 0; i < proc_cnt; ++i) if (!vis[i]) dfs_tree_build(m, procs, proc_cnt, i, 0, vis, flo);
    }

    // Re-anchor ONLY the same selectable identity. A group row, child row and
    // flat/tree process row are different targets even when they share a PID.
    // If the identity is absent or incompatible (view change, filter, collapse,
    // PID reuse), clear selection instead of ever falling back to a row index.
    int restored = -1;
    if (m->has_selection) {
        for (int i = 0; i < m->row_count; ++i) {
            const TmViewRow* r = &m->rows[i];
            if (r->kind == TM_ROW_SECTION) continue;
            if (m->sel_is_group && r->kind == TM_ROW_GROUP) {
                if (strcmp(m->groups[r->group_idx].group_key, m->sel_group_key) == 0) { restored = i; break; }
            } else if (!m->sel_is_group && (r->kind == TM_ROW_PROC || r->kind == TM_ROW_CHILD) && r->proc_idx >= 0) {
                if (procs[r->proc_idx].pid == m->sel_pid && procs[r->proc_idx].create_time == m->sel_create_time) {
                    restored = i; break;
                }
            }
        }
    }
    if (restored >= 0) {
        m->selected_row = restored;
        m->has_selection = 1;
    } else if (m->has_selection) {
        clear_selection(m);
    } else {
        m->selected_row = -1;
    }
    if (m->scroll_row >= m->row_count) m->scroll_row = m->row_count > 0 ? m->row_count - 1 : 0;
    if (m->scroll_row < 0) m->scroll_row = 0;
}

// ============================================================================
// Responsive Full-Width Column Layout (Zero Fixed 900px Cramping on 2560px Displays!)
// ============================================================================

void tm_model_compute_columns(TmViewModel* m, const ZrqFullFrame* frame, int client_w, int dpi) {
    m->col_count = 0;
    int margin = scale_px(12, dpi);
    int usable_w = client_w - margin * 2;
    if (usable_w < scale_px(640, dpi)) usable_w = scale_px(640, dpi);

    // Format crisp live system totals for the 2-line column headers
    char tot_cpu[32] = "0.0%", tot_mem[32] = "0%", tot_dsk[32] = "0%", tot_net[32] = "0%", tot_gpu[32] = "...", tot_gmem[32] = "";
    if (frame) {
        if(!frame->core_count) strcpy(tot_cpu,"n/a");
        else snprintf(tot_cpu, sizeof(tot_cpu), "%u.%u%%", frame->cpu_total_permille / 10, frame->cpu_total_permille % 10);
        uint64_t ram_u = frame->sys.ram_total_mb >= frame->sys.ram_avail_mb ? (frame->sys.ram_total_mb - frame->sys.ram_avail_mb) : 0;
        uint64_t ram_pct = frame->sys.ram_total_mb > 0 ? (ram_u * 100ULL) / frame->sys.ram_total_mb : 0;
        snprintf(tot_mem, sizeof(tot_mem), "%llu%%", (unsigned long long)ram_pct);
        snprintf(tot_dsk, sizeof(tot_dsk), "%u%%", (frame->disk_active_permille + 5) / 10);
        char nmbps[24]; tm_fmt_net_mbps(frame->net_rx_kbs + frame->net_tx_kbs, nmbps, sizeof(nmbps));
        snprintf(tot_net, sizeof(tot_net), "%u%% · %s", (frame->net_util_permille + 5) / 10, nmbps);

        if (frame->gpu_pdh_state == ZRQ_GPU_STATE_OK) {
            snprintf(tot_gpu, sizeof(tot_gpu), "%u.%u%%", frame->gpu_wddm_permille / 10, frame->gpu_wddm_permille % 10);
        } else if (frame->gpu_pdh_state == ZRQ_GPU_STATE_WARMING) {
            snprintf(tot_gpu, sizeof(tot_gpu), "...");
        } else {
            snprintf(tot_gpu, sizeof(tot_gpu), "n/a");
        }
        if (frame->sys.gpu_vram_total_mb > 0) {
            snprintf(tot_gmem, sizeof(tot_gmem), "%.1f/%.0fG",
                (double)frame->sys.gpu_vram_used_mb / 1024.0, (double)frame->sys.gpu_vram_total_mb / 1024.0);
        } else if (frame->gpu_adapter_count > 0 && frame->gpus[0].dedicated_total_mb > 0) {
            snprintf(tot_gmem, sizeof(tot_gmem), "%.1f/%.0fG",
                (double)frame->gpus[0].dedicated_used_mb / 1024.0, (double)frame->gpus[0].dedicated_total_mb / 1024.0);
        }
    }

    // Build column list according to active view mode + optional toggles
    typedef struct { int id; int base_w; int align_r; const char* lbl; const char* tot; } Def;
    Def defs[TM_MAX_COLS];
    int nd = 0;

    if (m->view_mode == TM_VIEW_APPS) {
        defs[nd++] = (Def){ TM_COL_NAME,    0,   0, "Name",          "" };
        defs[nd++] = (Def){ TM_COL_CPU,     84,  1, "CPU",           tot_cpu };
        defs[nd++] = (Def){ TM_COL_MEM,     106, 1, "Memory",        tot_mem };
        defs[nd++] = (Def){ TM_COL_DISK,    96,  1, "Disk",          tot_dsk };
        defs[nd++] = (Def){ TM_COL_NET,     140, 1, "Network",       tot_net };
        defs[nd++] = (Def){ TM_COL_GPU,     96,  1, "GPU",           tot_gpu };
        if (m->show_gpu_mem_col && usable_w >= scale_px(860, dpi)) {
            defs[nd++] = (Def){ TM_COL_GPU_MEM, 96, 1, "GPU Mem", tot_gmem };
        }
        if (m->show_commit_col) {
            defs[nd++] = (Def){ TM_COL_COMMIT, 94, 1, "Commit", "" };
        }
        if (m->show_proc_io_col && usable_w >= scale_px(1020, dpi)) {
            defs[nd++] = (Def){ TM_COL_PROC_IO, 92, 1, "Proc I/O", "" };
        }
        if (m->show_tcp_conn_col && usable_w >= scale_px(1040, dpi)) {
            defs[nd++] = (Def){ TM_COL_TCP_CONN, 78, 1, "TCP Conn", "" };
        }
        if (m->show_thr_hnd_cols) {
            defs[nd++] = (Def){ TM_COL_THREADS, 68, 1, "Threads", "" };
            defs[nd++] = (Def){ TM_COL_HANDLES, 76, 1, "Handles", "" };
        }
    } else {
        // Details & Tree views: full diagnostic columns (Name, PID, CPU, Mem PrivWS, Commit, WS, Disk, Network, GPU %, GPU Mem, Thr, Hnd)
        defs[nd++] = (Def){ TM_COL_NAME,    0,   0, m->view_mode == TM_VIEW_TREE ? "Process Tree" : "Process (.exe)", "" };
        defs[nd++] = (Def){ TM_COL_PID,     64,  1, "PID",      "" };
        defs[nd++] = (Def){ TM_COL_CPU,     74,  1, "CPU",      tot_cpu };
        defs[nd++] = (Def){ TM_COL_MEM,     94,  1, "Priv WS",  tot_mem };
        defs[nd++] = (Def){ TM_COL_COMMIT,  92,  1, "Commit",   "" };
        if (usable_w >= scale_px(1280, dpi)) {
            defs[nd++] = (Def){ TM_COL_WS, 88, 1, "Total WS", "" };
        }
        defs[nd++] = (Def){ TM_COL_DISK,    88,  1, "Disk",     tot_dsk };
        defs[nd++] = (Def){ TM_COL_NET,     136, 1, "Network",  tot_net };
        defs[nd++] = (Def){ TM_COL_GPU,     82,  1, "GPU %",    tot_gpu };
        // Keep optional GPU memory off until the ordinary ten-column Details
        // layout has breathing room; otherwise proportional compression clips
        // the Network total and neighbouring headers.
        if (usable_w >= scale_px(1160, dpi)) {
            defs[nd++] = (Def){ TM_COL_GPU_MEM, 84, 1, "GPU Mem", tot_gmem };
        }
        defs[nd++] = (Def){ TM_COL_THREADS, 62,  1, "Threads",    "" };
        defs[nd++] = (Def){ TM_COL_HANDLES, 70,  1, "Hnds",     "" };
    }

    // Scale numeric column widths slightly up on ultra-wide (e.g. 2560px) screens so table breathes cleanly!
    int gap = scale_px(6, dpi);
    int fixed_sum = 0;
    int col_ws[TM_MAX_COLS];
    double wide_boost = (usable_w > scale_px(1400, dpi)) ? 1.25 : ((usable_w > scale_px(1150, dpi)) ? 1.10 : 1.0);
    for (int i = 1; i < nd; ++i) {
        col_ws[i] = (int)(scale_px(defs[i].base_w, dpi) * wide_boost);
        fixed_sum += col_ws[i] + gap;
    }
    int name_w = usable_w - fixed_sum;
    int min_name = scale_px(210, dpi);
    if (name_w < min_name) {
        // Compress numeric columns proportionally so ALL totals still fit with ZERO horizontal scroll!
        int avail_num = usable_w - min_name - gap * (nd - 1);
        int raw_num = fixed_sum - gap * (nd - 1);
        if (avail_num > 100 && raw_num > 0) {
            for (int i = 1; i < nd; ++i) col_ws[i] = (col_ws[i] * avail_num) / raw_num;
        }
        name_w = min_name;
    }
    col_ws[0] = name_w;

    int cx = margin;
    for (int i = 0; i < nd; ++i) {
        TmColSpec* cs = &m->cols[m->col_count++];
        cs->col_id = defs[i].id;
        cs->x = cx;
        cs->w = col_ws[i];
        cs->align_right = defs[i].align_r;
        snprintf(cs->label, sizeof(cs->label), "%s", defs[i].lbl);
        snprintf(cs->total_str, sizeof(cs->total_str), "%s", defs[i].tot);
        cx += col_ws[i] + gap;
    }
}

int tm_model_hit_column(const TmViewModel* m, int x) {
    for (int i = 0; i < m->col_count; ++i) {
        if (x >= m->cols[i].x && x <= m->cols[i].x + m->cols[i].w) return m->cols[i].col_id;
    }
    return -1;
}
