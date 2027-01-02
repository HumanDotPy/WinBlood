#ifndef ZRQ_TM_MODEL_H
#define ZRQ_TM_MODEL_H

#include <stdint.h>
#include <stddef.h>
#include "../../zrq_gov_core/c/probe_win32.h"

#ifdef __cplusplus
extern "C" {
#endif

// Processes tab view modes
#define TM_VIEW_APPS     0  // Consumer default: grouped apps with icons, expandable children, clean totals
#define TM_VIEW_DETAILS  1  // Power-user / agent flat view: raw .exe, PID, PrivWS, Commit, WS, Thr, Hnd, Disk, Net, GPU%, GPUMem
#define TM_VIEW_TREE     2  // Parent-child process hierarchy with indentation

// Unified logical sort column IDs
#define TM_COL_NAME      0
#define TM_COL_PID       1
#define TM_COL_CPU       2
#define TM_COL_MEM       3  // Active Private Working Set (Taskmgr Processes "Memory"!)
#define TM_COL_DISK      4  // ACTUAL Physical Disk R+W bytes/sec (StorDiag ETW, MB/s!)
#define TM_COL_NET       5  // ACTUAL External Network TX+RX bytes/sec (TCPIP ETW, Mbps!)
#define TM_COL_GPU       6  // WDDM per-engine GPU utilization (%)
#define TM_COL_GPU_MEM   7  // WDDM dedicated GPU memory (MiB)
#define TM_COL_COMMIT    8  // Private Commit (Details / optional)
#define TM_COL_WS        9  // Total Working Set (Details / optional)
#define TM_COL_THREADS  10  // Details / optional
#define TM_COL_HANDLES  11  // Details / optional
#define TM_COL_PROC_IO  12  // Optional Generic Process I/O (incl. cache/pipes/net — NOT physical disk!)
#define TM_COL_TCP_CONN 13  // Optional Active TCPv4 socket count (NOT network Mbps!)

#define TM_MAX_GROUPS    512
#define TM_MAX_ROWS      1600
#define TM_MAX_EXPANDED  64
#define TM_MAX_COLS      14

// Row kinds inside the virtualized Processes list
#define TM_ROW_SECTION   0  // Non-selectable header ("Apps (12)" / "Background processes (180)")
#define TM_ROW_GROUP     1  // Collapsible/expandable app group ("Microsoft Edge (42)")
#define TM_ROW_CHILD     2  // Indented child process inside an expanded group
#define TM_ROW_PROC      3  // Standalone process row (Details or Tree mode)

typedef struct {
    char     group_key[272];     // Normalized lowercase grouping key
    char     display_name[80];  // Friendly app name ("Microsoft Edge", "Antigravity", "Thoth Terminal")
    char     exe_path[260];     // Representative exe path for icon lookup & "Open file location"
    char     gpu_eng_name[20];  // Winning dominant GPU engine label across group
    uint32_t cpu_permille;      // Sum of children (clamped 1000)
    uint64_t mem_priv_ws;       // Sum of Active Private Working Set
    uint64_t mem_commit;        // Sum of Private Commit
    uint64_t mem_ws;            // Sum of Total Working Set
    uint64_t proc_io_kbs;       // Sum of generic Process I/O KB/s (incl. cache/pipes/net!)
    uint64_t disk_r_bps;        // Sum of ACTUAL physical disk read bytes/sec (StorDiag ETW!)
    uint64_t disk_w_bps;        // Sum of ACTUAL physical disk write bytes/sec (StorDiag ETW!)
    uint64_t disk_paging_bps;   // Sum of ACTUAL physical disk paging bytes/sec
    uint8_t  disk_io_cnt;       // Active per-physical-disk slices across group (0..4)
    uint8_t  pad_d[7];
    ZrqProcDiskIo disk_io[4];   // Merged per-physical-disk R/W breakdown for group!
    uint64_t net_tx_bps;        // Sum of external (non-loopback) send bytes/sec (TCPIP ETW!)
    uint64_t net_rx_bps;        // Sum of external (non-loopback) recv bytes/sec (TCPIP ETW!)
    uint64_t net_lo_bps;        // Sum of loopback TX+RX bytes/sec
    uint64_t net_tcp_bps;       // Sum of external TCP TX+RX bytes/sec
    uint64_t net_udp_bps;       // Sum of external UDP TX+RX bytes/sec
    uint32_t tcp_conns;         // Sum of active TCPv4 sockets (diagnostic only!)
    uint32_t gpu_util_permille; // Exact multi-engine group util: max_eng(min(1000, sum_pid))
    uint64_t gpu_vram_bytes;    // Sum of dedicated GPU memory
    uint64_t gpu_shared_bytes;  // Sum of shared GPU memory
    uint32_t threads;
    uint32_t handles;
    uint32_t flags;             // ZRQ_PFLAG_HAS_WINDOW | ZRQ_PFLAG_ECO_MODE | ZRQ_PFLAG_PROTECTED (if ALL protected)
    uint32_t child_count;
    uint32_t first_child_idx;   // Index into model->group_children[]
    uint8_t  is_expanded;
    uint8_t  gpu_adapter_idx;
    uint16_t pad;
} TmAppGroup;

typedef struct {
    uint8_t  kind;              // TM_ROW_*
    uint8_t  depth;             // Tree indentation depth (or 1 for TM_ROW_CHILD)
    uint16_t group_idx;         // Index into model->groups[] (valid for GROUP/CHILD)
    int32_t  proc_idx;          // Index into procs[] (valid for CHILD/PROC; primary PID for single-proc GROUP)
    char     section_label[64]; // Only for TM_ROW_SECTION
} TmViewRow;

typedef struct {
    int col_id;                 // TM_COL_*
    int x;
    int w;
    int align_right;
    char label[28];
    char total_str[32];         // Line 1 live system total (empty in Details-only columns)
} TmColSpec;

typedef struct {
    int view_mode;              // TM_VIEW_APPS / DETAILS / TREE
    int sort_col;               // TM_COL_*
    int sort_desc;              // 1=desc, 0=asc
    int show_gpu_mem_col;       // Optional consumer column toggle (off by default)
    int show_commit_col;        // Optional consumer column toggle (default 0)
    int show_thr_hnd_cols;      // Optional consumer column toggle (default 0)
    int show_proc_io_col;       // Optional generic Process I/O (incl. cache/pipes/net) toggle
    int show_tcp_conn_col;      // Optional TCP socket count toggle
    char filter[128];

    // Expanded app groups persisted across live refreshes
    char expanded_keys[TM_MAX_EXPANDED][272];
    int  expanded_count;

    // Stable selection identity across live re-sorts
    uint8_t  has_selection;
    uint8_t  sel_is_group;
    char     sel_group_key[272];
    uint32_t sel_pid;
    uint64_t sel_create_time;
    int      selected_row;
    int      scroll_row;

    // Computed app groups & flat display rows
    TmAppGroup groups[TM_MAX_GROUPS];
    int        group_count;
    int        group_children[ZRQ_MAX_PROCS]; // Maps contiguous slice -> index into procs[]
    int        app_group_count;
    int        bg_group_count;

    TmViewRow  rows[TM_MAX_ROWS];
    int        row_count;

    // Last responsive column layout
    TmColSpec  cols[TM_MAX_COLS];
    int        col_count;
} TmViewModel;

void tm_model_init(TmViewModel* m);
void tm_model_rebuild(TmViewModel* m, const ZrqFullFrame* frame, const ZrqProcInfo* procs, int proc_cnt);
void tm_model_toggle_expand(TmViewModel* m, int row_idx);
void tm_model_select_row(TmViewModel* m, int row_idx, const ZrqProcInfo* procs);
void tm_model_click_sort(TmViewModel* m, int col_id);
void tm_model_compute_columns(TmViewModel* m, const ZrqFullFrame* frame, int client_w, int dpi);
int  tm_model_hit_column(const TmViewModel* m, int x);

// Helper formatting routines (consistent human units across table, headers & inspector)
void tm_fmt_bytes(uint64_t bytes, char* out, size_t cap);
void tm_fmt_kbs_rate(uint64_t kbs, char* out, size_t cap);
void tm_fmt_bps_mbs(uint64_t bps, char* out, size_t cap);
void tm_fmt_net_mbps(uint64_t kbs, char* out, size_t cap);
void tm_fmt_bps_mbps(uint64_t bps, char* out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
