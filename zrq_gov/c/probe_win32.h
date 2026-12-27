#ifndef ZRQ_PROBE_WIN32_H
#define ZRQ_PROBE_WIN32_H

#include <stdint.h>
#include <stddef.h>
#include "etw_ionet.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZRQ_MAX_CORES      1024
#define ZRQ_MAX_DISKS      16
#define ZRQ_MAX_PROCS      1024
#define ZRQ_MAX_GPUS       8
#define ZRQ_MAX_GPU_TUPLES 512

// GPU per-process PDH telemetry availability (tri-state: NEVER emit false zeros!)
#define ZRQ_GPU_STATE_UNAVAILABLE 0u
#define ZRQ_GPU_STATE_WARMING     1u
#define ZRQ_GPU_STATE_OK          2u

// Per-process status flags
#define ZRQ_PFLAG_HAS_WINDOW  1u
#define ZRQ_PFLAG_ECO_MODE    2u
#define ZRQ_PFLAG_PROTECTED   4u

// Capture feature flags (allow ultra-low-overhead hidden Flight Recorder sampling!)
#define ZRQ_CAP_TCP        1u
#define ZRQ_CAP_EXE        2u
#define ZRQ_CAP_GPU_PROCS  4u
#define ZRQ_CAP_WINDOWS    8u
#define ZRQ_CAP_ETW_IONET  16u
#define ZRQ_CAP_ALL        (ZRQ_CAP_TCP | ZRQ_CAP_EXE | ZRQ_CAP_GPU_PROCS | ZRQ_CAP_WINDOWS | ZRQ_CAP_ETW_IONET)

// Safe user-initiated process action results
#define ZRQ_ACT_OK             0
#define ZRQ_ACT_PROTECTED      1
#define ZRQ_ACT_STALE_IDENTITY 2
#define ZRQ_ACT_ACCESS_DENIED  3
#define ZRQ_ACT_EXITED         4
#define ZRQ_ACT_NO_WINDOW      5
#define ZRQ_ACT_ERROR          6

// Preserved v1 flat C ABI struct matching zrq_gov.RawSample (@repr(C))
typedef struct {
    uint64_t ram_total_mb;
    uint64_t ram_avail_mb;
    uint64_t commit_used_mb;
    uint64_t commit_limit_mb;
    uint64_t nonpaged_pool_mb;
    uint64_t paged_pool_mb;
    uint64_t proc_count;
    uint64_t thread_count;
    uint64_t handle_count;
    uint64_t tcp_out_segs;
    uint64_t tcp_retrans_segs;
    uint64_t tcp_attempt_fails;
    uint64_t tcp_curr_estab;
    uint64_t gpu_ok;
    uint64_t gpu_vram_used_mb;
    uint64_t gpu_vram_total_mb;
    uint64_t gpu_temp_c;
    uint64_t gpu_power_mw;
    uint64_t gpu_util_pct;
    uint64_t gpu_throttle_mask;
    uint64_t pagefile_on_c;
    uint64_t pagefile_on_d;
    uint64_t search_read_kb;
    uint64_t search_write_kb;
    uint64_t top_handle_pid;
    uint64_t top_handle_count;
    uint64_t top_commit_pid;
    uint64_t top_commit_mb;
    uint64_t uptime_sec;
} ZrqRawSample;

// Per-adapter WDDM GPU telemetry (supports multi-GPU: e.g. NVIDIA RTX 2080 SUPER + Intel UHD 630)
typedef struct {
    uint32_t luid_low;
    int32_t  luid_high;
    uint8_t  is_software;
    uint8_t  active;
    uint16_t pad;
    uint32_t util_permille;      // WDDM max across all engines on this adapter (0..1000)
    uint32_t eng_3d_pm;
    uint32_t eng_copy_pm;
    uint32_t eng_viddec_pm;
    uint32_t eng_videnc_pm;
    uint32_t eng_compute_pm;
    uint64_t dedicated_used_mb;
    uint64_t dedicated_total_mb;
    uint64_t shared_used_mb;
    uint64_t shared_total_mb;
    char     name[96];
    char     dominant_eng[24];
} ZrqGpuAdapterInfo;

// Per-(PID, Adapter, Engine) non-zero active sample for exact grouped multi-engine aggregation
typedef struct {
    uint32_t pid;
    uint16_t eng_key;       // (adapter_idx << 8) | (eng_idx & 0xFF)
    uint16_t util_permille; // 0..1000
    uint8_t  adapter_idx;
    char     eng_name[19];
} ZrqGpuPidEng;

// Per-process physical disk breakdown slice (actual StorDiag physical disk R/W bytes/sec!)
typedef struct {
    uint8_t  disk_num;
    uint8_t  pad[7];
    uint64_t read_bps;
    uint64_t write_bps;
} ZrqProcDiskIo;

// Rich per-process live row (NtQuerySystemInformation + WDDM PDH GPU + StorDiag/TCPIP ETW + cached metadata)
typedef struct {
    uint32_t pid;
    uint32_t ppid;
    uint32_t threads;
    uint32_t handles;
    uint32_t cpu_permille;       // 0..1000 = 0.0%..100.0% of total CPU
    uint32_t tcp_conns;          // Active TCPv4 sockets (diagnostic only — NOT network Mbps!)
    uint32_t gpu_util_permille;  // WDDM max across all GPU engines for this PID (0..1000)
    uint32_t proc_flags;         // ZRQ_PFLAG_*
    uint8_t  gpu_adapter_idx;    // 0..ZRQ_MAX_GPUS-1, or 255 if none
    uint8_t  disk_io_cnt;        // Number of active physical disks in disk_io[] (0..4)
    uint8_t  pad_b[2];
    uint64_t priv_ws_bytes;      // Active Private Working Set (matches Windows Task Manager "Memory"!)
    uint64_t priv_bytes;         // Private Commit (PagefileUsage / PrivatePageCount)
    uint64_t ws_bytes;           // Total Working Set (includes shared DLLs & mapped files)
    uint64_t io_read_kbs;        // Generic Process I/O ReadTransferCount (incl. cache/pipes/net — NOT disk-only!)
    uint64_t io_write_kbs;       // Generic Process I/O WriteTransferCount (incl. cache/pipes/net — NOT disk-only!)
    uint64_t disk_r_bps;         // Actual Physical Disk Read bytes/sec (StorDiag ETW!)
    uint64_t disk_w_bps;         // Actual Physical Disk Write bytes/sec (StorDiag ETW!)
    uint64_t disk_paging_bps;    // Actual Physical Disk Paging R+W bytes/sec (StorDiag ETW 204/205!)
    ZrqProcDiskIo disk_io[4];    // Per-physical-disk R/W breakdown for expanded diagnostics!
    uint64_t net_tx_bps;         // External (non-loopback) TCP+UDP Send bytes/sec (TCPIP ETW!)
    uint64_t net_rx_bps;         // External (non-loopback) TCP+UDP Recv bytes/sec (TCPIP ETW!)
    uint64_t net_lo_bps;         // Loopback (127.0.0.0/8, ::1) TX+RX bytes/sec (kept distinct from NIC!)
    uint64_t net_tcp_bps;        // External TCP TX+RX bytes/sec
    uint64_t net_udp_bps;        // External UDP TX+RX bytes/sec
    uint64_t page_faults_ps;
    uint64_t gpu_vram_bytes;     // Dedicated GPU memory (WDDM GPU Process Memory, NVML fallback)
    uint64_t gpu_shared_bytes;   // Shared GPU memory (WDDM GPU Process Memory)
    uint64_t create_time;        // Exact 64-bit kernel CreateTime (for anti-PID-reuse verification!)
    char     name[64];           // Raw process image name (e.g. "Antigravity.exe")
    char     services[80];
    char     app_name[80];       // Clean consumer friendly name (PE FileDescription / curated fallback)
    char     win_title[96];      // Visible top-level window title if ZRQ_PFLAG_HAS_WINDOW
    char     gpu_eng_name[20];   // Dominant engine label (e.g. "3D", "Copy", "VideoDecode")
    char     exe_path[260];      // Cached full executable path (empty if protected/SYSTEM)
} ZrqProcInfo;

typedef struct {
    char     label[32];          // e.g. "1 C:" or "3 F: Z:"
    uint64_t read_kbs;
    uint64_t write_kbs;
    uint32_t avg_ms_x10;         // e.g. 245 = 24.5 ms avg transfer latency
    uint32_t queue_x10;          // e.g. 15 = 1.5 avg queue length
    uint32_t busy_pct;
    uint8_t  disk_num;           // Physical disk number parsed from label (matches StorDiag DeviceNumber!)
    uint8_t  pad[3];
} ZrqDiskStat;

typedef struct {
    uint64_t ts_ms;
    uint64_t tick_gap_ms;
    uint32_t cpu_total_permille;
    uint32_t core_count;
    uint32_t core_permille[ZRQ_MAX_CORES];
    uint64_t hard_faults_ps;
    uint64_t net_rx_kbs;
    uint64_t net_tx_kbs;
    uint64_t net_link_bps;
    uint32_t net_util_permille;
    uint32_t tcp_retrans_ps_x10; // Live retransmission rate (segs/s * 10) vs cumulative sys.tcp_retrans_segs!
    uint32_t disk_active_permille;
    uint32_t disk_count;
    uint64_t disk_total_kbs;
    uint32_t max_disk_ms_x10;
    uint32_t max_disk_queue_x10;
    uint32_t gpu_pdh_state;      // ZRQ_GPU_STATE_* (0=UNAVAILABLE, 1=WARMING, 2=OK)
    uint32_t gpu_wddm_permille;  // System WDDM max adapter engine utilization (matches Taskmgr Processes header!)
    uint32_t gpu_adapter_count;
    uint32_t gpu_tuple_count;
    // Bounded metadata-only ETW Disk+Net telemetry state, reconciliation & drop counters:
    uint32_t etw_providers;
    uint32_t etw_state;          // ZRQ_ETW_* (OFF/STARTING/ACTIVE/HELPER/DENIED/ERROR)
    uint32_t etw_last_err;
    uint64_t etw_events_ps;
    uint64_t etw_events_lost;
    uint64_t etw_buffers_lost;
    uint64_t etw_table_drops;
    uint64_t etw_disk_r_bps;     // ETW system physical disk read bytes/sec
    uint64_t etw_disk_w_bps;     // ETW system physical disk write bytes/sec
    uint64_t etw_disk_paging_bps;// ETW system paging disk bytes/sec
    uint64_t etw_disk_unk_bps;   // Unattributed (PID=-1 / overflow) physical disk bytes/sec
    uint64_t etw_disk_exited_bps;// Exited-mid-tick PIDs physical disk bytes/sec
    uint64_t etw_net_ext_tx_bps; // ETW external (non-loopback) send bytes/sec
    uint64_t etw_net_ext_rx_bps; // ETW external (non-loopback) recv bytes/sec
    uint64_t etw_net_lo_bps;     // ETW loopback TX+RX bytes/sec (kept distinct from NIC!)
    uint64_t etw_net_unk_bps;    // Unmapped TCB external bytes/sec
    uint64_t etw_net_exited_bps; // Exited-mid-tick PIDs external net bytes/sec
    char     busy_disk[32];
    ZrqDiskStat disks[ZRQ_MAX_DISKS];
    ZrqGpuAdapterInfo gpus[ZRQ_MAX_GPUS];
    ZrqGpuPidEng gpu_tuples[ZRQ_MAX_GPU_TUPLES];
    ZrqRawSample sys;
    uint32_t proc_count_actual;
    uint32_t collector_us;       // Self-measured collector time in microseconds (for collector vs UI benchmarking!)
} ZrqFullFrame;

typedef struct {
    int32_t  exit_code;
    int32_t  hit_timeout;
    int32_t  hit_mem_limit;
    int32_t  pad;
    uint64_t peak_mem_bytes;
    uint64_t elapsed_ms;
    uint64_t cpu_ms;
} ZrqBoundedResult;

// v1 FFI
int32_t  zrq_probe_system(ZrqRawSample* out);
uint64_t zrq_probe_top_handle_name(uint8_t* dst, size_t cap);
uint64_t zrq_probe_top_commit_name(uint8_t* dst, size_t cap);
void     zrq_probe_sleep_ms(uint32_t ms);

// v2 FFI (rich telemetry, WDDM GPU, JSON exporters, safe Job-Object runner)
int32_t  zrq_probe_capture_full_ex(ZrqFullFrame* frame_out, ZrqProcInfo* procs_out, uint32_t max_procs, uint32_t flags);
int32_t  zrq_probe_capture_full(ZrqFullFrame* frame_out, ZrqProcInfo* procs_out, uint32_t max_procs);
void     zrq_probe_release_ui_queries(void);
void     zrq_probe_set_etw_enabled(int enabled);
int      zrq_probe_get_etw_enabled(void);
int32_t  zrq_probe_etw_connect_helper(const char* pipe_name);
int32_t  zrq_probe_etw_helper_run(uint32_t parent_pid, const uint8_t* pipe, size_t pipe_len, const uint8_t* sid, size_t sid_len);
int32_t  zrq_probe_current_user_sid(char* out, size_t cap);
uint64_t zrq_probe_format_frame_json(const ZrqFullFrame* f, const ZrqProcInfo* procs, uint32_t n, uint8_t* dst, size_t cap, uint32_t max_procs);
uint64_t zrq_probe_full_json(uint8_t* dst, size_t cap, uint32_t max_procs);
uint64_t zrq_probe_services_json(uint8_t* dst, size_t cap);
uint64_t zrq_probe_startup_json(uint8_t* dst, size_t cap);
uint64_t zrq_probe_storage_json(uint8_t* dst, size_t cap);
int32_t  zrq_probe_run_bounded(
    const char* cmdline, size_t cmd_len,
    uint64_t max_ram_mb, uint32_t cpu_pct, uint32_t timeout_sec,
    ZrqBoundedResult* res_out
);

// Safe, non-elevated user-initiated process actions (strict PID + CreateTime verification on open handle!)
int32_t  zrq_proc_verify_identity(uint32_t pid, uint64_t expected_create_time);
int32_t  zrq_proc_graceful_close(uint32_t pid, uint64_t expected_create_time);
int32_t  zrq_proc_terminate(uint32_t pid, uint64_t expected_create_time, uint32_t* win32_err_out);
int32_t  zrq_proc_terminate_tree(uint32_t root_pid, uint64_t expected_create_time, uint32_t* killed_out, uint32_t* denied_out);

#ifdef __cplusplus
}
#endif

#endif
