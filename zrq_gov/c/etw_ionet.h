#pragma once
#include <stdint.h>
#include <stddef.h>

// ZeroRequiem Bounded Metadata-Only ETW Physical Disk + Per-Process Network Aggregator
//
// Providers (all work NON-ELEVATED for members of BUILTIN\Performance Log Users;
// fallback ephemeral UAC helper available ONLY on explicit user click if ACCESS_DENIED):
//   1. Microsoft-Windows-StorDiag ({F5D05B38-80A6-4653-825D-C414E4AB3C68})
//      Kernel-filtered via EVENT_FILTER_TYPE_EVENT_ID to Events 202..207 ONLY:
//        - 202/204/206: Physical Disk Read / PagingRead / LowMemoryRead Dispatch
//        - 203/205/207: Physical Disk Write / PagingWrite / LowMemoryWrite Dispatch
//      Extracts ONLY: DeviceNumber (physical disk #), LengthOfTransfer (bytes), ProcessId, paging flag.
//      ZERO file paths, ZERO file contents, ZERO persistent traces.
//   2. Microsoft-Windows-TCPIP ({2F07E2EE-15DB-40F1-90EF-9D7BA282188A})
//      Kernel-filtered via EVENT_FILTER_TYPE_EVENT_ID to 8 events ONLY:
//        - 1300 (CaptureState Rundown), 1017 (Accept), 1033 (Connect), 1038 (Close): TCB -> (PID, is_loopback)
//        - 1332 (TcpDataTransferSend), 1074 (TcpDataTransferReceive): TCP bytes sent/received
//        - 1169 (UdpEndpointSendMessages), 1170 (UdpEndpointReceiveMessages): UDP bytes + PID + is_loopback
//      Computes is_loopback in-register and IMMEDIATELY discards IP addresses.
//      ZERO packet payloads, ZERO remote IP/hostname retention, ZERO persistent traces.

#define ZRQ_ETW_OFF         0u
#define ZRQ_ETW_STARTING    1u
#define ZRQ_ETW_ACTIVE      2u  // Direct non-elevated (or already elevated) in-process ETW
#define ZRQ_ETW_HELPER      3u  // Ephemeral user-approved elevated helper over owner-SID pipe
#define ZRQ_ETW_DENIED      4u  // StartTrace/EnableTrace returned ERROR_ACCESS_DENIED (needs user approval)
#define ZRQ_ETW_ERROR       5u

#define ZRQ_ETW_MAX_PIDS    1024u
#define ZRQ_ETW_PROC_DISKS  4u
#define ZRQ_ETW_MAX_DISKS   16u

typedef struct {
    uint8_t  disk_num;
    uint8_t  pad[7];
    uint64_t read_bytes;
    uint64_t write_bytes;
} ZrqEtwDiskSlice;

typedef struct {
    uint32_t pid;
    uint8_t  disk_cnt;
    uint8_t  pad[3];
    uint64_t disk_r_bytes;
    uint64_t disk_w_bytes;
    uint64_t disk_paging_bytes;
    ZrqEtwDiskSlice disks[ZRQ_ETW_PROC_DISKS];
    uint64_t net_tx_bytes;      // External (non-loopback) TCP + UDP TX bytes
    uint64_t net_rx_bytes;      // External (non-loopback) TCP + UDP RX bytes
    uint64_t net_lo_tx_bytes;   // Loopback (127.0.0.0/8, ::1) TCP + UDP TX bytes
    uint64_t net_lo_rx_bytes;   // Loopback (127.0.0.0/8, ::1) TCP + UDP RX bytes
    uint64_t net_tcp_bytes;     // External TCP TX+RX bytes
    uint64_t net_udp_bytes;     // External UDP TX+RX bytes
} ZrqEtwPidDelta;

typedef struct {
    uint32_t state;             // ZRQ_ETW_*
    uint32_t last_win_err;
    uint64_t window_ms;         // Exact elapsed ms since previous harvest
    uint64_t events_total;
    uint64_t disk_events;
    uint64_t net_events;
    uint64_t events_lost;
    uint64_t buffers_lost;
    uint64_t table_drops;
    // System-wide ETW totals for exact reconciliation against PDH PhysicalDisk & NIC GetIfTable2:
    uint64_t total_disk_r_bytes;
    uint64_t total_disk_w_bytes;
    uint64_t total_disk_paging_bytes;
    uint64_t unknown_disk_r_bytes;  // PID == 0xFFFFFFFF or overflowed
    uint64_t unknown_disk_w_bytes;
    uint64_t total_net_ext_tx_bytes;
    uint64_t total_net_ext_rx_bytes;
    uint64_t total_net_lo_bytes;
    uint64_t unknown_net_tx_bytes;  // Unmapped TCB (before rundown or race)
    uint64_t unknown_net_rx_bytes;
    uint64_t per_disk_r_bytes[ZRQ_ETW_MAX_DISKS];
    uint64_t per_disk_w_bytes[ZRQ_ETW_MAX_DISKS];
    uint32_t pid_count;
    uint32_t providers; // bit 0 disk, bit 1 network. Old helpers report unknown (0).
    ZrqEtwPidDelta pids[ZRQ_ETW_MAX_PIDS];
} ZrqEtwSnapshot;

// Direct in-process lifecycle (zero UAC when user is in Performance Log Users or elevated)
int32_t  zrq_etw_start(void);
void     zrq_etw_stop(void);
uint32_t zrq_etw_get_state(void);
uint32_t zrq_etw_get_last_error(void);
void     zrq_etw_flush(void);

// Atomically harvests & resets the per-tick accumulators into `out`.
// Also polls helper pipe if connected to an explicit user-approved ephemeral helper.
int32_t  zrq_etw_harvest(ZrqEtwSnapshot* out);

// Explicit user-approved ephemeral elevated helper IPC (ONLY invoked when user clicks Enable after DENIED!)
// Client side (called by non-elevated UI):
int32_t  zrq_etw_connect_helper_pipe(const char* pipe_name);
void     zrq_etw_disconnect_helper(void);

// Server side (invoked by `zrq-gov.exe etw-helper --parent-pid <pid> --pipe <name> --owner-sid <sid>`):
// Strictly metadata-only, Protected-SDDL owner-only DACL, auto-stops ETW & exits when parent exits!
int32_t  zrq_etw_run_helper_server(uint32_t parent_pid, const char* pipe_name, const char* owner_sid);
