#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#define INITGUID

#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <evntrace.h>
#include <evntcons.h>
#include <sddl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "etw_ionet.h"

// Official Windows Manifest-Based Providers (both work NON-ELEVATED in Performance Log Users!):
// Microsoft-Windows-StorDiag {F5D05B38-80A6-4653-825D-C414E4AB3C68}
static const GUID ZRQ_GUID_STORDIAG = {
    0xF5D05B38, 0x80A6, 0x4653, { 0x82, 0x5D, 0xC4, 0x14, 0xE4, 0xAB, 0x3C, 0x68 }
};
// Microsoft-Windows-TCPIP {2F07E2EE-15DB-40F1-90EF-9D7BA282188A}
static const GUID ZRQ_GUID_TCPIP = {
    0x2F07E2EE, 0x15DB, 0x40F1, { 0x90, 0xEF, 0x9D, 0x7B, 0xA2, 0x82, 0x18, 0x8A }
};

// ============================================================================
// Bounded TCB -> (PID, is_loopback) Map (ZERO IP Address Retention!)
// ============================================================================

typedef struct {
    uint64_t tcb;
    uint32_t pid;
    uint32_t gen;
    uint8_t  is_lo;
    uint8_t  used;
} TcbMapSlot;

#define TCB_MAP_SIZE 4096u
#define TCB_MAP_MASK (TCB_MAP_SIZE - 1u)

static TcbMapSlot g_tcb_map[TCB_MAP_SIZE];
static uint32_t   g_tcb_gen = 1;

static uint32_t rd_u32(const uint8_t* b, size_t off, size_t len) {
    if (off + 4 > len) return 0;
    uint32_t v; memcpy(&v, b + off, 4); return v;
}

static uint64_t rd_u64(const uint8_t* b, size_t off, size_t len) {
    if (off + 8 > len) return 0;
    uint64_t v; memcpy(&v, b + off, 8); return v;
}

// Inspects sockaddr ONLY in-register to classify loopback (127.0.0.0/8, ::1, ::ffff:127.x.x.x)
// and immediately discards the address — zero destination/IP retention!
static uint8_t sockaddr_is_loopback(const uint8_t* sa, uint32_t len) {
    if (!sa || len < 8) return 0;
    uint16_t fam = 0;
    memcpy(&fam, sa, 2);
    if (fam == AF_INET && len >= 8) {
        return (sa[4] == 127) ? 1 : 0;
    }
    if (fam == AF_INET6 && len >= 24) {
        const uint8_t* ip = sa + 8;
        int all0 = 1;
        for (int i = 0; i < 15; ++i) { if (ip[i] != 0) { all0 = 0; break; } }
        if (all0 && ip[15] == 1) return 1;
        int v4m = 1;
        for (int i = 0; i < 10; ++i) { if (ip[i] != 0) { v4m = 0; break; } }
        if (v4m && ip[10] == 0xFF && ip[11] == 0xFF && ip[12] == 127) return 1;
    }
    return 0;
}

static void tcb_map_put(uint64_t tcb, uint32_t pid, uint8_t is_lo) {
    if (!tcb) return;
    size_t idx = (size_t)((tcb * 11400714819323198485ULL) >> 52) & TCB_MAP_MASK;
    TcbMapSlot* oldest = NULL;
    for (int p = 0; p < 32; ++p) {
        TcbMapSlot* s = &g_tcb_map[(idx + (size_t)p) & TCB_MAP_MASK];
        if (!s->used || s->tcb == tcb) {
            s->used = 1; s->tcb = tcb; s->pid = pid; s->is_lo = is_lo; s->gen = ++g_tcb_gen;
            return;
        }
        if (!oldest || s->gen < oldest->gen) oldest = s;
    }
    if (oldest) {
        oldest->used = 1; oldest->tcb = tcb; oldest->pid = pid; oldest->is_lo = is_lo; oldest->gen = ++g_tcb_gen;
    }
}

static void tcb_map_remove(uint64_t tcb) {
    if (!tcb) return;
    size_t idx = (size_t)((tcb * 11400714819323198485ULL) >> 52) & TCB_MAP_MASK;
    for (int p = 0; p < 32; ++p) {
        TcbMapSlot* s = &g_tcb_map[(idx + (size_t)p) & TCB_MAP_MASK];
        if (!s->used) return;
        if (s->tcb == tcb) { s->tcb = 0; s->pid = 0; s->gen = 0; return; }
    }
}

static const TcbMapSlot* tcb_map_find(uint64_t tcb) {
    if (!tcb) return NULL;
    size_t idx = (size_t)((tcb * 11400714819323198485ULL) >> 52) & TCB_MAP_MASK;
    for (int p = 0; p < 32; ++p) {
        const TcbMapSlot* s = &g_tcb_map[(idx + (size_t)p) & TCB_MAP_MASK];
        if (!s->used) return NULL;
        if (s->tcb == tcb) return s;
    }
    return NULL;
}

// ============================================================================
// Bounded Per-Tick Accumulator (Single Writer Thread + Rare 1 Hz UI Harvest)
// ============================================================================

#define PID_HASH_SIZE 2048u
#define PID_HASH_MASK (PID_HASH_SIZE - 1u)

typedef struct {
    uint64_t events_total;
    uint64_t disk_events;
    uint64_t net_events;
    uint64_t buf_events_lost;
    uint64_t table_drops;
    uint64_t total_disk_r_bytes;
    uint64_t total_disk_w_bytes;
    uint64_t total_disk_paging_bytes;
    uint64_t unknown_disk_r_bytes;
    uint64_t unknown_disk_w_bytes;
    uint64_t total_net_ext_tx_bytes;
    uint64_t total_net_ext_rx_bytes;
    uint64_t total_net_lo_bytes;
    uint64_t unknown_net_tx_bytes;
    uint64_t unknown_net_rx_bytes;
    uint64_t per_disk_r_bytes[ZRQ_ETW_MAX_DISKS];
    uint64_t per_disk_w_bytes[ZRQ_ETW_MAX_DISKS];
    uint32_t pid_count;
    int16_t  pid_hash[PID_HASH_SIZE]; // index into pids[], or -1
    ZrqEtwPidDelta pids[ZRQ_ETW_MAX_PIDS];
} EtwAccum;

static CRITICAL_SECTION g_etw_cs;
static int              g_etw_cs_init = 0;
static EtwAccum         g_acc;

static volatile uint32_t g_etw_state = ZRQ_ETW_OFF;
static uint32_t providers;
static volatile uint32_t g_etw_last_err = 0;
static TRACEHANDLE       g_h_session = 0;
static TRACEHANDLE       g_h_consume = INVALID_PROCESSTRACE_HANDLE;
static HANDLE            g_h_thread = NULL;
static WCHAR             g_sess_name[96];
static uint64_t          g_last_harvest_ms = 0;
static uint64_t          g_prev_sess_ev_lost = 0;
static uint64_t          g_prev_sess_buf_lost = 0;

// Optional Helper Pipe Client Handle (used ONLY when standard user explicitly approves UAC helper)
static HANDLE            g_helper_pipe = INVALID_HANDLE_VALUE;

static void ensure_cs(void) {
    if (!g_etw_cs_init) {
        InitializeCriticalSection(&g_etw_cs);
        g_etw_cs_init = 1;
    }
}

static void reset_accum_locked(void) {
    memset(&g_acc, 0, sizeof(g_acc));
    memset(g_acc.pid_hash, 0xFF, sizeof(g_acc.pid_hash)); // -1
}

static ZrqEtwPidDelta* accum_pid_slot_locked(uint32_t pid) {
    size_t idx = (size_t)(((uint64_t)pid * 2654435761ULL) & PID_HASH_MASK);
    for (int p = 0; p < 32; ++p) {
        size_t pos = (idx + (size_t)p) & PID_HASH_MASK;
        int16_t slot = g_acc.pid_hash[pos];
        if (slot < 0) {
            if (g_acc.pid_count >= ZRQ_ETW_MAX_PIDS) {
                g_acc.table_drops++;
                return NULL;
            }
            int16_t ni = (int16_t)g_acc.pid_count++;
            g_acc.pid_hash[pos] = ni;
            ZrqEtwPidDelta* d = &g_acc.pids[ni];
            memset(d, 0, sizeof(*d));
            d->pid = pid;
            return d;
        }
        if (g_acc.pids[slot].pid == pid) return &g_acc.pids[slot];
    }
    g_acc.table_drops++;
    return NULL;
}

static void record_pid_disk_slice(ZrqEtwPidDelta* pd, uint8_t disk_num, uint64_t bytes, int is_write) {
    for (uint8_t i = 0; i < pd->disk_cnt; ++i) {
        if (pd->disks[i].disk_num == disk_num) {
            if (is_write) pd->disks[i].write_bytes += bytes;
            else pd->disks[i].read_bytes += bytes;
            return;
        }
    }
    if (pd->disk_cnt < ZRQ_ETW_PROC_DISKS) {
        ZrqEtwDiskSlice* s = &pd->disks[pd->disk_cnt++];
        s->disk_num = disk_num;
        s->read_bytes = is_write ? 0 : bytes;
        s->write_bytes = is_write ? bytes : 0;
    } else {
        // Replace smallest active disk slot if this disk now has more traffic
        uint8_t min_i = 0;
        uint64_t min_tot = pd->disks[0].read_bytes + pd->disks[0].write_bytes;
        for (uint8_t i = 1; i < ZRQ_ETW_PROC_DISKS; ++i) {
            uint64_t t = pd->disks[i].read_bytes + pd->disks[i].write_bytes;
            if (t < min_tot) { min_tot = t; min_i = i; }
        }
        if (bytes > min_tot) {
            pd->disks[min_i].disk_num = disk_num;
            pd->disks[min_i].read_bytes = is_write ? 0 : bytes;
            pd->disks[min_i].write_bytes = is_write ? bytes : 0;
        }
    }
}

// ============================================================================
// Ultra-Fast ETW Real-Time Event Callback (Zero Allocations, Zero TDH Overhead)
// ============================================================================

static ULONG WINAPI etw_buffer_cb(PEVENT_TRACE_LOGFILEW buf) {
    if (buf && buf->EventsLost > 0) {
        EnterCriticalSection(&g_etw_cs);
        g_acc.buf_events_lost += buf->EventsLost;
        LeaveCriticalSection(&g_etw_cs);
    }
    return TRUE;
}

static void WINAPI etw_event_cb(PEVENT_RECORD ev) {
    if (!ev) return;
    const uint16_t id = ev->EventHeader.EventDescriptor.Id;
    const uint8_t* u = (const uint8_t*)ev->UserData;
    const size_t ulen = (size_t)ev->UserDataLength;

    // Fast Provider Check 1: Microsoft-Windows-StorDiag (Events 202..207 Physical Disk Dispatch)
    if (IsEqualGUID(&ev->EventHeader.ProviderId, &ZRQ_GUID_STORDIAG)) {
        if (id < 202 || id > 207 || !u || ulen < 21) return;
        uint32_t dev = rd_u32(u, 0, ulen);
        uint64_t bytes = rd_u64(u, 13, ulen);
        if (bytes == 0 || bytes > (256ULL * 1024 * 1024)) return;
        int is_write = (id == 203 || id == 205 || id == 207);
        int is_paging = (id == 204 || id == 205);
        uint32_t pid = ev->EventHeader.ProcessId;

        EnterCriticalSection(&g_etw_cs);
        g_acc.events_total++;
        g_acc.disk_events++;
        if (is_write) g_acc.total_disk_w_bytes += bytes;
        else g_acc.total_disk_r_bytes += bytes;
        if (is_paging) g_acc.total_disk_paging_bytes += bytes;
        if (dev < ZRQ_ETW_MAX_DISKS) {
            if (is_write) g_acc.per_disk_w_bytes[dev] += bytes;
            else g_acc.per_disk_r_bytes[dev] += bytes;
        }
        if (pid == 0xFFFFFFFFu) {
            if (is_write) g_acc.unknown_disk_w_bytes += bytes;
            else g_acc.unknown_disk_r_bytes += bytes;
        } else {
            ZrqEtwPidDelta* pd = accum_pid_slot_locked(pid);
            if (pd) {
                if (is_write) pd->disk_w_bytes += bytes;
                else pd->disk_r_bytes += bytes;
                if (is_paging) pd->disk_paging_bytes += bytes;
                if (dev < 255) record_pid_disk_slice(pd, (uint8_t)dev, bytes, is_write);
            } else {
                if (is_write) g_acc.unknown_disk_w_bytes += bytes;
                else g_acc.unknown_disk_r_bytes += bytes;
            }
        }
        LeaveCriticalSection(&g_etw_cs);
        return;
    }

    // Fast Provider Check 2: Microsoft-Windows-TCPIP (Metadata-Only TCP/UDP Byte Counts)
    if (IsEqualGUID(&ev->EventHeader.ProviderId, &ZRQ_GUID_TCPIP)) {
        if (!u || ulen < 12) return;

        // Connection Lifecycle / Rundown (no CS needed — TCB map is strictly single-thread owned by consumer!)
        if (id == 1300) {
            // TcpConnectionRundown: Tcb(8), LocalLen(4), Local(L), RemoteLen(4), Remote(R), State(4), Pid(4)
            if (ulen < 24) return;
            uint64_t tcb = rd_u64(u, 0, ulen);
            uint32_t ll = rd_u32(u, 8, ulen);
            if (ll > 64 || 16 + (size_t)ll > ulen) return;
            uint32_t rl = rd_u32(u, 12 + ll, ulen);
            if (rl > 64 || 24 + (size_t)ll + (size_t)rl > ulen) return;
            uint8_t lo = (uint8_t)(sockaddr_is_loopback(u + 12, ll) | sockaddr_is_loopback(u + 16 + ll, rl));
            uint32_t pid = rd_u32(u, 20 + ll + rl, ulen);
            tcb_map_put(tcb, pid, lo);
            return;
        }
        if (id == 1017 || id == 1033 || id == 1038) {
            // LocalLen(4), Local(L), RemoteLen(4), Remote(R), Status(4), Pid(4), Comp(4), Tcb(8)
            uint32_t ll = rd_u32(u, 0, ulen);
            if (ll > 64 || 8 + (size_t)ll > ulen) return;
            uint32_t rl = rd_u32(u, 4 + ll, ulen);
            if (rl > 64 || 28 + (size_t)ll + (size_t)rl > ulen) return;
            size_t base = 8 + (size_t)ll + (size_t)rl;
            uint32_t pid = rd_u32(u, base + 4, ulen);
            uint64_t tcb = rd_u64(u, base + 12, ulen);
            if (id == 1038) {
                tcb_map_remove(tcb);
            } else {
                uint8_t lo = (uint8_t)(sockaddr_is_loopback(u + 4, ll) | sockaddr_is_loopback(u + 8 + ll, rl));
                tcb_map_put(tcb, pid, lo);
            }
            return;
        }

        // TCP Send (1332 TcpDataTransferSend) & TCP Receive (1074 TcpDataTransferReceive)
        if (id == 1332 || id == 1074) {
            uint64_t tcb = rd_u64(u, 0, ulen);
            uint32_t bytes = (id == 1332) ? ((ulen >= 20) ? rd_u32(u, 16, ulen) : 0) : rd_u32(u, 8, ulen);
            if (bytes == 0 || bytes > (64u * 1024u * 1024u)) return;
            const TcbMapSlot* s = tcb_map_find(tcb);
            int is_tx = (id == 1332);

            EnterCriticalSection(&g_etw_cs);
            g_acc.events_total++;
            g_acc.net_events++;
            if (s && s->pid != 0xFFFFFFFFu) {
                if (s->is_lo) g_acc.total_net_lo_bytes += bytes;
                else if (is_tx) g_acc.total_net_ext_tx_bytes += bytes;
                else g_acc.total_net_ext_rx_bytes += bytes;

                ZrqEtwPidDelta* pd = accum_pid_slot_locked(s->pid);
                if (pd) {
                    if (s->is_lo) {
                        if (is_tx) pd->net_lo_tx_bytes += bytes; else pd->net_lo_rx_bytes += bytes;
                    } else {
                        if (is_tx) pd->net_tx_bytes += bytes; else pd->net_rx_bytes += bytes;
                        pd->net_tcp_bytes += bytes;
                    }
                } else if (!s->is_lo) {
                    if (is_tx) g_acc.unknown_net_tx_bytes += bytes; else g_acc.unknown_net_rx_bytes += bytes;
                }
            } else {
                // Unknown TCB (e.g. race during initial rundown): check inline sockaddr on 1332 if present
                uint8_t lo = 0;
                if (id == 1332 && ulen >= 80) {
                    uint32_t ll = rd_u32(u, 72, ulen);
                    if (ll <= 64 && 76 + (size_t)ll + 4 <= ulen) {
                        uint32_t rl = rd_u32(u, 76 + ll, ulen);
                        if (rl <= 64 && 80 + (size_t)ll + (size_t)rl <= ulen) {
                            lo = (uint8_t)(sockaddr_is_loopback(u + 76, ll) | sockaddr_is_loopback(u + 80 + ll, rl));
                        }
                    }
                }
                if (lo) {
                    g_acc.total_net_lo_bytes += bytes;
                } else {
                    if (is_tx) { g_acc.total_net_ext_tx_bytes += bytes; g_acc.unknown_net_tx_bytes += bytes; }
                    else       { g_acc.total_net_ext_rx_bytes += bytes; g_acc.unknown_net_rx_bytes += bytes; }
                }
            }
            LeaveCriticalSection(&g_etw_cs);
            return;
        }

        // UDP Send (1169) & UDP Receive (1170)
        if (id == 1169 || id == 1170) {
            // Endpoint(8 @ 0), NumMessages(4 @ 8), NumBytes(4 @ 12), LocalLen(4 @ 16), Local(L @ 20), RemoteLen(4), Remote(R), Pid(4)
            if (ulen < 28) return;
            uint32_t bytes = rd_u32(u, 12, ulen);
            if (bytes == 0 || bytes > (64u * 1024u * 1024u)) return;
            uint32_t ll = rd_u32(u, 16, ulen);
            if (ll > 64 || 24 + (size_t)ll > ulen) return;
            uint32_t rl = rd_u32(u, 20 + ll, ulen);
            if (rl > 64 || 28 + (size_t)ll + (size_t)rl > ulen) return;
            uint8_t lo = (uint8_t)(sockaddr_is_loopback(u + 20, ll) | sockaddr_is_loopback(u + 24 + ll, rl));
            uint32_t pid = rd_u32(u, 24 + ll + rl, ulen);
            int is_tx = (id == 1169);

            EnterCriticalSection(&g_etw_cs);
            g_acc.events_total++;
            g_acc.net_events++;
            if (lo) g_acc.total_net_lo_bytes += bytes;
            else if (is_tx) g_acc.total_net_ext_tx_bytes += bytes;
            else g_acc.total_net_ext_rx_bytes += bytes;

            if (pid != 0xFFFFFFFFu) {
                ZrqEtwPidDelta* pd = accum_pid_slot_locked(pid);
                if (pd) {
                    if (lo) {
                        if (is_tx) pd->net_lo_tx_bytes += bytes; else pd->net_lo_rx_bytes += bytes;
                    } else {
                        if (is_tx) pd->net_tx_bytes += bytes; else pd->net_rx_bytes += bytes;
                        pd->net_udp_bytes += bytes;
                    }
                } else if (!lo) {
                    if (is_tx) g_acc.unknown_net_tx_bytes += bytes; else g_acc.unknown_net_rx_bytes += bytes;
                }
            } else if (!lo) {
                if (is_tx) g_acc.unknown_net_tx_bytes += bytes; else g_acc.unknown_net_rx_bytes += bytes;
            }
            LeaveCriticalSection(&g_etw_cs);
            return;
        }
    }
}

static DWORD WINAPI etw_consumer_thread(LPVOID lp) {
    (void)lp;
    TRACEHANDLE th = g_h_consume;
    if (th != INVALID_PROCESSTRACE_HANDLE) {
        ProcessTrace(&th, 1, NULL, NULL);
    }
    return 0;
}

static size_t init_trace_props(uint8_t* buf, size_t cap) {
    memset(buf, 0, cap);
    PEVENT_TRACE_PROPERTIES p = (PEVENT_TRACE_PROPERTIES)buf;
    p->Wnode.BufferSize = (ULONG)cap;
    p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    p->Wnode.ClientContext = 1; // QPC timestamps
    p->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    p->BufferSize = 64;         // 64 KiB per buffer (lean memory footprint)
    p->MinimumBuffers = 4;
    p->MaximumBuffers = 24;     // Hard cap <= 1.5 MiB kernel ring buffers
    p->FlushTimer = 1;          // 1s real-time flush matching Task Manager cadence
    p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    return cap;
}

// Automatically cleans up any orphaned ZeroRequiem_IoNet_<dead_pid> ETW sessions left behind
// if an earlier instance was hard-terminated (TerminateProcess / Job kill / crash)!
static void sweep_dead_zrq_sessions(void) {
    enum { MAX_SESS = 64 };
    const size_t entry_sz = sizeof(EVENT_TRACE_PROPERTIES) + 256 * sizeof(WCHAR);
    uint8_t* block = (uint8_t*)calloc(MAX_SESS, entry_sz);
    if (!block) return;
    PEVENT_TRACE_PROPERTIES arr[MAX_SESS];
    for (int i = 0; i < MAX_SESS; ++i) {
        arr[i] = (PEVENT_TRACE_PROPERTIES)(block + (size_t)i * entry_sz);
        arr[i]->Wnode.BufferSize = (ULONG)entry_sz;
        arr[i]->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    }
    ULONG cnt = 0;
    if (QueryAllTracesW(arr, MAX_SESS, &cnt) == ERROR_SUCCESS) {
        DWORD my_pid = GetCurrentProcessId();
        for (ULONG i = 0; i < cnt; ++i) {
            const WCHAR* nm = (const WCHAR*)((const uint8_t*)arr[i] + arr[i]->LoggerNameOffset);
            if (wcsncmp(nm, L"ZeroRequiem_IoNet_", 18) != 0) continue;
            unsigned long pid = wcstoul(nm + 18, NULL, 10);
            if (pid == 0 || pid == my_pid) continue;
            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
            int dead = 0;
            if (!hp) {
                if (GetLastError() == ERROR_INVALID_PARAMETER) dead = 1;
            } else {
                DWORD ec = 0;
                if (GetExitCodeProcess(hp, &ec) && ec != STILL_ACTIVE) dead = 1;
                CloseHandle(hp);
            }
            if (dead) {
                uint8_t sbuf[sizeof(EVENT_TRACE_PROPERTIES) + 256 * sizeof(WCHAR)];
                init_trace_props(sbuf, sizeof(sbuf));
                ControlTraceW(0, nm, (PEVENT_TRACE_PROPERTIES)sbuf, EVENT_TRACE_CONTROL_STOP);
            }
        }
    }
    free(block);
}

static uint64_t next_provider_attempt;

static ULONG enable_missing(TRACEHANDLE hs, uint64_t now) {
    next_provider_attempt = now + 30000;
    uint32_t previous = providers;
    // 1. Enable Microsoft-Windows-StorDiag with surgical kernel-level EventID filter (202..207 ONLY!)
    size_t sd_fsz = FIELD_OFFSET(EVENT_FILTER_EVENT_ID, Events) + 6 * sizeof(USHORT);
    uint8_t sd_fbuf[sizeof(EVENT_FILTER_EVENT_ID) + 6 * sizeof(USHORT)];
    PEVENT_FILTER_EVENT_ID sd_eid = (PEVENT_FILTER_EVENT_ID)sd_fbuf;
    sd_eid->FilterIn = TRUE; sd_eid->Reserved = 0; sd_eid->Count = 6;
    USHORT sd_ids[6] = { 202, 203, 204, 205, 206, 207 };
    memcpy(sd_eid->Events, sd_ids, sizeof(sd_ids));
    EVENT_FILTER_DESCRIPTOR sd_fd = { (ULONGLONG)(uintptr_t)sd_eid, (ULONG)sd_fsz, EVENT_FILTER_TYPE_EVENT_ID };
    ENABLE_TRACE_PARAMETERS sd_ep; memset(&sd_ep, 0, sizeof(sd_ep));
    sd_ep.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
    sd_ep.EnableFilterDesc = &sd_fd; sd_ep.FilterDescCount = 1;
    ULONG rcSd = (previous & 1u) ? ERROR_SUCCESS : EnableTraceEx2(hs, &ZRQ_GUID_STORDIAG, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
        TRACE_LEVEL_INFORMATION, 0x07E00000ULL, 0, 0, &sd_ep);

    // 2. Enable Microsoft-Windows-TCPIP with surgical kernel-level EventID filter (8 metadata IDs ONLY!)
    size_t tc_fsz = FIELD_OFFSET(EVENT_FILTER_EVENT_ID, Events) + 8 * sizeof(USHORT);
    uint8_t tc_fbuf[sizeof(EVENT_FILTER_EVENT_ID) + 8 * sizeof(USHORT)];
    PEVENT_FILTER_EVENT_ID tc_eid = (PEVENT_FILTER_EVENT_ID)tc_fbuf;
    tc_eid->FilterIn = TRUE; tc_eid->Reserved = 0; tc_eid->Count = 8;
    USHORT tc_ids[8] = { 1017, 1033, 1038, 1074, 1169, 1170, 1300, 1332 };
    memcpy(tc_eid->Events, tc_ids, sizeof(tc_ids));
    EVENT_FILTER_DESCRIPTOR tc_fd = { (ULONGLONG)(uintptr_t)tc_eid, (ULONG)tc_fsz, EVENT_FILTER_TYPE_EVENT_ID };
    ENABLE_TRACE_PARAMETERS tc_ep; memset(&tc_ep, 0, sizeof(tc_ep));
    tc_ep.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
    tc_ep.EnableFilterDesc = &tc_fd; tc_ep.FilterDescCount = 1;
    ULONG rcTc = (previous & 2u) ? ERROR_SUCCESS : EnableTraceEx2(hs, &ZRQ_GUID_TCPIP, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
        TRACE_LEVEL_INFORMATION, 0xFFFFFFFFFFFFFFFFULL, 0, 0, &tc_ep);

    providers=(rcSd==ERROR_SUCCESS?1u:0u)|(rcTc==ERROR_SUCCESS?2u:0u);
    // Trigger immediate TCP connection rundown (Event 1300) so pre-existing sockets map to PIDs!
    if (!(previous & 2u) && rcTc == ERROR_SUCCESS) {
        EnableTraceEx2(hs, &ZRQ_GUID_TCPIP, EVENT_CONTROL_CODE_CAPTURE_STATE,
            TRACE_LEVEL_INFORMATION, 0xFFFFFFFFFFFFFFFFULL, 0, 0, &tc_ep);
    }

    if (rcSd == ERROR_ACCESS_DENIED || rcTc == ERROR_ACCESS_DENIED) return ERROR_ACCESS_DENIED;
    return rcSd ? rcSd : rcTc;
}

static void retry_missing(uint64_t now) {
    if (providers != 3 && g_h_session && now >= next_provider_attempt)
        g_etw_last_err = enable_missing(g_h_session, now);
}

int32_t zrq_etw_start(void) {
    ensure_cs();
    if (g_etw_state == ZRQ_ETW_ACTIVE || g_etw_state == ZRQ_ETW_HELPER) return 0;

    g_etw_state = ZRQ_ETW_STARTING;
    g_etw_last_err = 0;
    sweep_dead_zrq_sessions();
    _snwprintf(g_sess_name, 95, L"ZeroRequiem_IoNet_%lu", (unsigned long)GetCurrentProcessId());

    uint8_t pbuf[sizeof(EVENT_TRACE_PROPERTIES) + 256 * sizeof(WCHAR)];
    init_trace_props(pbuf, sizeof(pbuf));
    ControlTraceW(0, g_sess_name, (PEVENT_TRACE_PROPERTIES)pbuf, EVENT_TRACE_CONTROL_STOP);

    init_trace_props(pbuf, sizeof(pbuf));
    TRACEHANDLE hs = 0;
    ULONG rc = StartTraceW(&hs, g_sess_name, (PEVENT_TRACE_PROPERTIES)pbuf);
    if (rc != ERROR_SUCCESS) {
        g_etw_last_err = rc;
        g_etw_state = (rc == ERROR_ACCESS_DENIED) ? ZRQ_ETW_DENIED : ZRQ_ETW_ERROR;
        return -(int32_t)rc;
    }

    providers = 0;
    g_etw_last_err = enable_missing(hs, GetTickCount64());
    if (!providers) {
        init_trace_props(pbuf, sizeof(pbuf));
        ControlTraceW(hs, g_sess_name, (PEVENT_TRACE_PROPERTIES)pbuf, EVENT_TRACE_CONTROL_STOP);
        ULONG err = g_etw_last_err;
        g_etw_state = (err == ERROR_ACCESS_DENIED) ? ZRQ_ETW_DENIED : ZRQ_ETW_ERROR;
        return -(int32_t)err;
    }

    memset(g_tcb_map, 0, sizeof(g_tcb_map));
    EnterCriticalSection(&g_etw_cs);
    reset_accum_locked();
    LeaveCriticalSection(&g_etw_cs);
    g_prev_sess_ev_lost = 0;
    g_prev_sess_buf_lost = 0;
    g_last_harvest_ms = GetTickCount64();

    EVENT_TRACE_LOGFILEW lf;
    memset(&lf, 0, sizeof(lf));
    lf.LoggerName = g_sess_name;
    lf.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    lf.EventRecordCallback = etw_event_cb;
    lf.BufferCallback = etw_buffer_cb;

    TRACEHANDLE hc = OpenTraceW(&lf);
    if (hc == INVALID_PROCESSTRACE_HANDLE) {
        ULONG err = GetLastError();
        init_trace_props(pbuf, sizeof(pbuf));
        ControlTraceW(hs, g_sess_name, (PEVENT_TRACE_PROPERTIES)pbuf, EVENT_TRACE_CONTROL_STOP);
        g_etw_last_err = err;
        g_etw_state = (err == ERROR_ACCESS_DENIED) ? ZRQ_ETW_DENIED : ZRQ_ETW_ERROR;
        return -(int32_t)err;
    }

    g_h_session = hs;
    g_h_consume = hc;
    g_h_thread = CreateThread(NULL, 0, etw_consumer_thread, NULL, 0, NULL);
    if (!g_h_thread) {
        CloseTrace(hc);
        init_trace_props(pbuf, sizeof(pbuf));
        ControlTraceW(hs, g_sess_name, (PEVENT_TRACE_PROPERTIES)pbuf, EVENT_TRACE_CONTROL_STOP);
        g_h_session = 0;
        g_h_consume = INVALID_PROCESSTRACE_HANDLE;
        g_etw_state = ZRQ_ETW_ERROR;
        return -1;
    }

    g_etw_state = ZRQ_ETW_ACTIVE;
    return 0;
}

void zrq_etw_stop(void) {
    zrq_etw_disconnect_helper();
    if (g_h_consume != INVALID_PROCESSTRACE_HANDLE) {
        CloseTrace(g_h_consume);
        g_h_consume = INVALID_PROCESSTRACE_HANDLE;
    }
    if (g_h_session != 0) {
        uint8_t pbuf[sizeof(EVENT_TRACE_PROPERTIES) + 256 * sizeof(WCHAR)];
        init_trace_props(pbuf, sizeof(pbuf));
        ControlTraceW(g_h_session, g_sess_name, (PEVENT_TRACE_PROPERTIES)pbuf, EVENT_TRACE_CONTROL_STOP);
        g_h_session = 0;
    }
    if (g_h_thread) {
        WaitForSingleObject(g_h_thread, 2500);
        CloseHandle(g_h_thread);
        g_h_thread = NULL;
    }
    if (g_etw_cs_init) {
        EnterCriticalSection(&g_etw_cs);
        reset_accum_locked();
        LeaveCriticalSection(&g_etw_cs);
    }
    g_etw_state = ZRQ_ETW_OFF;
}

uint32_t zrq_etw_get_state(void) { return g_etw_state; }
uint32_t zrq_etw_get_last_error(void) { return g_etw_last_err; }

void zrq_etw_flush(void) {
    if (g_etw_state == ZRQ_ETW_ACTIVE && g_h_session != 0) {
        uint8_t pbuf[sizeof(EVENT_TRACE_PROPERTIES) + 256 * sizeof(WCHAR)];
        init_trace_props(pbuf, sizeof(pbuf));
        ControlTraceW(g_h_session, NULL, (PEVENT_TRACE_PROPERTIES)pbuf, EVENT_TRACE_CONTROL_FLUSH);
    }
}

static int32_t harvest_direct(ZrqEtwSnapshot* out) {
    uint64_t now_ms = GetTickCount64();
    uint64_t dt_ms = (g_last_harvest_ms > 0 && now_ms > g_last_harvest_ms) ? (now_ms - g_last_harvest_ms) : 0;
    g_last_harvest_ms = now_ms;

    // Query live kernel session EventsLost / RealTimeBuffersLost cleanly!
    uint64_t sess_ev_lost_delta = 0, sess_buf_lost_delta = 0;
    if (g_h_session != 0) {
        uint8_t pbuf[sizeof(EVENT_TRACE_PROPERTIES) + 256 * sizeof(WCHAR)];
        init_trace_props(pbuf, sizeof(pbuf));
        if (ControlTraceW(g_h_session, NULL, (PEVENT_TRACE_PROPERTIES)pbuf, EVENT_TRACE_CONTROL_QUERY) == ERROR_SUCCESS) {
            PEVENT_TRACE_PROPERTIES qp = (PEVENT_TRACE_PROPERTIES)pbuf;
            if (qp->EventsLost >= g_prev_sess_ev_lost) sess_ev_lost_delta = qp->EventsLost - g_prev_sess_ev_lost;
            if (qp->RealTimeBuffersLost >= g_prev_sess_buf_lost) sess_buf_lost_delta = qp->RealTimeBuffersLost - g_prev_sess_buf_lost;
            g_prev_sess_ev_lost = qp->EventsLost;
            g_prev_sess_buf_lost = qp->RealTimeBuffersLost;
        }
    }

    EnterCriticalSection(&g_etw_cs);
    out->providers=providers;
    out->state = g_etw_state;
    out->last_win_err = g_etw_last_err;
    out->window_ms = dt_ms;
    out->events_total = g_acc.events_total;
    out->disk_events = g_acc.disk_events;
    out->net_events = g_acc.net_events;
    out->events_lost = sess_ev_lost_delta + g_acc.buf_events_lost;
    out->buffers_lost = sess_buf_lost_delta;
    out->table_drops = g_acc.table_drops;
    out->total_disk_r_bytes = g_acc.total_disk_r_bytes;
    out->total_disk_w_bytes = g_acc.total_disk_w_bytes;
    out->total_disk_paging_bytes = g_acc.total_disk_paging_bytes;
    out->unknown_disk_r_bytes = g_acc.unknown_disk_r_bytes;
    out->unknown_disk_w_bytes = g_acc.unknown_disk_w_bytes;
    out->total_net_ext_tx_bytes = g_acc.total_net_ext_tx_bytes;
    out->total_net_ext_rx_bytes = g_acc.total_net_ext_rx_bytes;
    out->total_net_lo_bytes = g_acc.total_net_lo_bytes;
    out->unknown_net_tx_bytes = g_acc.unknown_net_tx_bytes;
    out->unknown_net_rx_bytes = g_acc.unknown_net_rx_bytes;
    memcpy(out->per_disk_r_bytes, g_acc.per_disk_r_bytes, sizeof(out->per_disk_r_bytes));
    memcpy(out->per_disk_w_bytes, g_acc.per_disk_w_bytes, sizeof(out->per_disk_w_bytes));
    out->pid_count = g_acc.pid_count;
    if (g_acc.pid_count > 0) {
        memcpy(out->pids, g_acc.pids, g_acc.pid_count * sizeof(ZrqEtwPidDelta));
    }
    reset_accum_locked();
    LeaveCriticalSection(&g_etw_cs);
    // Publish newly enabled counters only after the next sampling interval.
    retry_missing(now_ms);
    return 0;
}

// ============================================================================
// Ephemeral User-Approved Helper Pipe Protocol (Protected SDDL, Metadata-Only)
// Protocol: client writes 1 byte ('H'=harvest, 'Q'=quit);
//           server replies [uint32_t hdr_and_pids_len][ZrqEtwSnapshot truncated to pid_count]
// ============================================================================

static int pipe_read_exact(HANDLE h, void* dst, DWORD len) {
    uint8_t* p = (uint8_t*)dst;
    DWORD got = 0;
    while (got < len) {
        DWORD n = 0;
        if (!ReadFile(h, p + got, len - got, &n, NULL) || n == 0) return 0;
        got += n;
    }
    return 1;
}

static int pipe_write_exact(HANDLE h, const void* src, DWORD len) {
    const uint8_t* p = (const uint8_t*)src;
    DWORD sent = 0;
    while (sent < len) {
        DWORD n = 0;
        if (!WriteFile(h, p + sent, len - sent, &n, NULL) || n == 0) return 0;
        sent += n;
    }
    return 1;
}

int32_t zrq_etw_connect_helper_pipe(const char* pipe_name) {
    if (!pipe_name || !pipe_name[0]) return -1;
    zrq_etw_disconnect_helper();
    for (int tries = 0; tries < 40; ++tries) {
        HANDLE h = CreateFileA(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            g_helper_pipe = h;
            g_etw_state = ZRQ_ETW_HELPER;
            g_etw_last_err = 0;
            return 0;
        }
        Sleep(100);
    }
    g_etw_last_err = GetLastError();
    return -1;
}

void zrq_etw_disconnect_helper(void) {
    if (g_helper_pipe != INVALID_HANDLE_VALUE) {
        uint8_t q = 'Q';
        DWORD n = 0;
        WriteFile(g_helper_pipe, &q, 1, &n, NULL);
        CloseHandle(g_helper_pipe);
        g_helper_pipe = INVALID_HANDLE_VALUE;
        if (g_etw_state == ZRQ_ETW_HELPER) g_etw_state = ZRQ_ETW_OFF;
    }
}

int32_t zrq_etw_harvest(ZrqEtwSnapshot* out) {
    if (!out) return -1;
    memset(out, 0, offsetof(ZrqEtwSnapshot, pids));
    if (g_etw_state == ZRQ_ETW_ACTIVE) {
        return harvest_direct(out);
    }
    if (g_etw_state == ZRQ_ETW_HELPER && g_helper_pipe != INVALID_HANDLE_VALUE) {
        uint8_t req = 'H';
        uint32_t sz = 0;
        if (!pipe_write_exact(g_helper_pipe, &req, 1) ||
            !pipe_read_exact(g_helper_pipe, &sz, 4) ||
            sz < offsetof(ZrqEtwSnapshot, pids) || sz > sizeof(ZrqEtwSnapshot) ||
            !pipe_read_exact(g_helper_pipe, out, sz)) {
            zrq_etw_disconnect_helper();
            out->state = ZRQ_ETW_OFF;
            return -1;
        }
        out->state = ZRQ_ETW_HELPER;
        return 0;
    }
    out->state = g_etw_state;
    out->last_win_err = g_etw_last_err;
    return -1;
}

// Ephemeral helper server: strictly binds Protected-SDDL DACL to (SY + BA + owner_sid),
// monitors parent UI handle, serves ONLY aggregated metadata snapshots, and auto-stops ETW on exit!
int32_t zrq_etw_run_helper_server(uint32_t parent_pid, const char* pipe_name, const char* owner_sid) {
    if (!pipe_name || !pipe_name[0] || !owner_sid || !owner_sid[0]) return 2;

    HANDLE hParent = NULL;
    if (parent_pid > 4) {
        hParent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
        if (!hParent) return 3; // Parent already gone — refuse to run orphaned!
    }

    char sddl[256];
    snprintf(sddl, sizeof(sddl), "D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;%s)", owner_sid);
    PSECURITY_DESCRIPTOR psd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl, SDDL_REVISION_1, &psd, NULL)) {
        if (hParent) CloseHandle(hParent);
        return 4;
    }

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = psd;
    sa.bInheritHandle = FALSE;

    // Single instance strictly for the owning UI client! (160 KiB out buffer fits full snapshot in 1 frame)
    HANDLE hp = CreateNamedPipeA(
        pipe_name,
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 163840, 4096, 2000, &sa
    );
    LocalFree(psd);
    if (hp == INVALID_HANDLE_VALUE) {
        if (hParent) CloseHandle(hParent);
        return 5;
    }

    if (zrq_etw_start() != 0) {
        CloseHandle(hp);
        if (hParent) CloseHandle(hParent);
        return 6;
    }

    HANDLE hEv = CreateEventW(NULL, TRUE, FALSE, NULL);
    OVERLAPPED ov; memset(&ov, 0, sizeof(ov)); ov.hEvent = hEv;

    // Wait for parent client to connect (abort if parent dies or 15s timeout!)
    int connected = 0;
    if (ConnectNamedPipe(hp, &ov)) {
        connected = 1;
    } else if (GetLastError() == ERROR_PIPE_CONNECTED) {
        connected = 1;
    } else if (GetLastError() == ERROR_IO_PENDING) {
        HANDLE waits[2] = { hEv, hParent };
        DWORD wr = WaitForMultipleObjects(hParent ? 2 : 1, waits, FALSE, 15000);
        if (wr == WAIT_OBJECT_0) connected = 1;
        else CancelIoEx(hp, &ov);
    }

    ZrqEtwSnapshot* snap = (ZrqEtwSnapshot*)malloc(sizeof(ZrqEtwSnapshot));
    while (connected && snap) {
        if (hParent && WaitForSingleObject(hParent, 0) == WAIT_OBJECT_0) break;
        ResetEvent(hEv);
        memset(&ov, 0, sizeof(ov)); ov.hEvent = hEv;
        uint8_t op = 0;
        DWORD n = 0;
        BOOL ok = ReadFile(hp, &op, 1, &n, &ov);
        if (!ok) {
            if (GetLastError() == ERROR_IO_PENDING) {
                HANDLE waits[2] = { hEv, hParent };
                DWORD wr = WaitForMultipleObjects(hParent ? 2 : 1, waits, FALSE, 10000);
                if (wr != WAIT_OBJECT_0) { CancelIoEx(hp, &ov); break; }
                if (!GetOverlappedResult(hp, &ov, &n, FALSE) || n == 0) break;
            } else break;
        }
        if (op == 'Q') break;
        if (op == 'H') {
            harvest_direct(snap);
            uint32_t payload_sz = (uint32_t)(offsetof(ZrqEtwSnapshot, pids) + snap->pid_count * sizeof(ZrqEtwPidDelta));
            ResetEvent(hEv); memset(&ov, 0, sizeof(ov)); ov.hEvent = hEv;
            DWORD wn = 0;
            if (!WriteFile(hp, &payload_sz, 4, &wn, &ov)) {
                if (GetLastError() != ERROR_IO_PENDING || !GetOverlappedResult(hp, &ov, &wn, TRUE)) break;
            }
            ResetEvent(hEv); memset(&ov, 0, sizeof(ov)); ov.hEvent = hEv;
            if (!WriteFile(hp, snap, payload_sz, &wn, &ov)) {
                if (GetLastError() != ERROR_IO_PENDING || !GetOverlappedResult(hp, &ov, &wn, TRUE)) break;
            }
        }
    }

    free(snap);
    zrq_etw_stop();
    DisconnectNamedPipe(hp);
    CloseHandle(hp);
    CloseHandle(hEv);
    if (hParent) CloseHandle(hParent);
    return 0;
}
