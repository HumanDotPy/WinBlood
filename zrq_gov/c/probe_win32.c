#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winternl.h>
#include <psapi.h>
#include <iphlpapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include "processor_groups.h"
#include <sddl.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include "probe_win32.h"

// ============================================================================
// Dynamic DXGI 1.1 Adapter Enumeration (Maps WDDM LUID -> Exact GPU Name & VRAM)
// ============================================================================

typedef struct _ZRQ_DXGI_ADAPTER_DESC1 {
    WCHAR  Description[128];
    UINT   VendorId;
    UINT   DeviceId;
    UINT   SubSysId;
    UINT   Revision;
    SIZE_T DedicatedVideoMemory;
    SIZE_T DedicatedSystemMemory;
    SIZE_T SharedSystemMemory;
    LUID   AdapterLuid;
    UINT   Flags;
} ZRQ_DXGI_ADAPTER_DESC1;

typedef struct _ZRQ_IDXGIAdapter1Vtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void*, const GUID*, void**);
    ULONG   (STDMETHODCALLTYPE *AddRef)(void*);
    ULONG   (STDMETHODCALLTYPE *Release)(void*);
    HRESULT (STDMETHODCALLTYPE *SetPrivateData)(void*, const GUID*, UINT, const void*);
    HRESULT (STDMETHODCALLTYPE *SetPrivateDataInterface)(void*, const GUID*, const void*);
    HRESULT (STDMETHODCALLTYPE *GetPrivateData)(void*, const GUID*, UINT*, void*);
    HRESULT (STDMETHODCALLTYPE *GetParent)(void*, const GUID*, void**);
    HRESULT (STDMETHODCALLTYPE *EnumOutputs)(void*, UINT, void**);
    HRESULT (STDMETHODCALLTYPE *GetDesc)(void*, void*);
    HRESULT (STDMETHODCALLTYPE *CheckInterfaceSupport)(void*, const GUID*, LARGE_INTEGER*);
    HRESULT (STDMETHODCALLTYPE *GetDesc1)(void*, ZRQ_DXGI_ADAPTER_DESC1*);
} ZRQ_IDXGIAdapter1Vtbl;

typedef struct { ZRQ_IDXGIAdapter1Vtbl* lpVtbl; } ZRQ_IDXGIAdapter1;

typedef struct _ZRQ_IDXGIFactory1Vtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void*, const GUID*, void**);
    ULONG   (STDMETHODCALLTYPE *AddRef)(void*);
    ULONG   (STDMETHODCALLTYPE *Release)(void*);
    HRESULT (STDMETHODCALLTYPE *SetPrivateData)(void*, const GUID*, UINT, const void*);
    HRESULT (STDMETHODCALLTYPE *SetPrivateDataInterface)(void*, const GUID*, const void*);
    HRESULT (STDMETHODCALLTYPE *GetPrivateData)(void*, const GUID*, UINT*, void*);
    HRESULT (STDMETHODCALLTYPE *GetParent)(void*, const GUID*, void**);
    HRESULT (STDMETHODCALLTYPE *EnumAdapters)(void*, UINT, void**);
    HRESULT (STDMETHODCALLTYPE *MakeWindowAssociation)(void*, HWND, UINT);
    HRESULT (STDMETHODCALLTYPE *GetWindowAssociation)(void*, HWND*);
    HRESULT (STDMETHODCALLTYPE *CreateSwapChain)(void*, void*, void*, void**);
    HRESULT (STDMETHODCALLTYPE *CreateSoftwareAdapter)(void*, HMODULE, void**);
    HRESULT (STDMETHODCALLTYPE *EnumAdapters1)(void*, UINT, ZRQ_IDXGIAdapter1**);
    BOOL    (STDMETHODCALLTYPE *IsCurrent)(void*);
} ZRQ_IDXGIFactory1Vtbl;

typedef struct { ZRQ_IDXGIFactory1Vtbl* lpVtbl; } ZRQ_IDXGIFactory1;
typedef HRESULT (WINAPI *CreateDXGIFactory1_fn)(const GUID*, void**);

static const GUID ZRQ_IID_IDXGIFactory1 = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };

static ZrqGpuAdapterInfo g_dxgi_adapters[ZRQ_MAX_GPUS];
static uint32_t g_dxgi_count = 0;
static int g_dxgi_init_done = 0;

static void ensure_dxgi_adapters(void) {
    if (g_dxgi_init_done) return;
    g_dxgi_init_done = 1;
    g_dxgi_count = 0;
    HMODULE hdx = LoadLibraryA("dxgi.dll");
    if (!hdx) return;
    CreateDXGIFactory1_fn pCreate = (CreateDXGIFactory1_fn)GetProcAddress(hdx, "CreateDXGIFactory1");
    if (!pCreate) return;
    ZRQ_IDXGIFactory1* fac = NULL;
    if (FAILED(pCreate(&ZRQ_IID_IDXGIFactory1, (void**)&fac)) || !fac) return;
    for (UINT i = 0; g_dxgi_count < ZRQ_MAX_GPUS; ++i) {
        ZRQ_IDXGIAdapter1* ad = NULL;
        if (FAILED(fac->lpVtbl->EnumAdapters1(fac, i, &ad)) || !ad) break;
        ZRQ_DXGI_ADAPTER_DESC1 desc;
        memset(&desc, 0, sizeof(desc));
        if (SUCCEEDED(ad->lpVtbl->GetDesc1(ad, &desc))) {
            ZrqGpuAdapterInfo* ga = &g_dxgi_adapters[g_dxgi_count++];
            memset(ga, 0, sizeof(*ga));
            ga->luid_low = (uint32_t)desc.AdapterLuid.LowPart;
            ga->luid_high = (int32_t)desc.AdapterLuid.HighPart;
            ga->is_software = (desc.Flags & 2u) ? 1 : 0;
            ga->dedicated_total_mb = (uint64_t)desc.DedicatedVideoMemory / (1024ULL * 1024ULL);
            ga->shared_total_mb = (uint64_t)desc.SharedSystemMemory / (1024ULL * 1024ULL);
            WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, ga->name, sizeof(ga->name) - 1, NULL, NULL);
        }
        ad->lpVtbl->Release(ad);
    }
    fac->lpVtbl->Release(fac);
}

// ============================================================================
// Dynamic NVML (NVIDIA Board Telemetry: Total Util, VRAM, Temp, Power, Throttle)
// ============================================================================

typedef int (*nvmlInit_fn)(void);
typedef int (*nvmlDeviceGetHandleByIndex_fn)(unsigned int, void**);
typedef struct { unsigned long long total; unsigned long long free; unsigned long long used; } NvmlMemory;
typedef int (*nvmlDeviceGetMemoryInfo_fn)(void*, NvmlMemory*);
typedef int (*nvmlDeviceGetTemperature_fn)(void*, int, unsigned int*);
typedef int (*nvmlDeviceGetPowerUsage_fn)(void*, unsigned int*);
typedef struct { unsigned int gpu; unsigned int memory; } NvmlUtil;
typedef int (*nvmlDeviceGetUtilizationRates_fn)(void*, NvmlUtil*);
typedef int (*nvmlDeviceGetCurrentClocksThrottleReasons_fn)(void*, unsigned long long*);
typedef struct {
    unsigned int pid;
    unsigned long long usedGpuMemory;
    unsigned int gpuInstanceId;
    unsigned int computeInstanceId;
} NvmlProcInfoV2;
typedef int (*nvmlDeviceGetRunningProcs_fn)(void*, unsigned int*, NvmlProcInfoV2*);

static HMODULE g_nvml = NULL;
static int g_nvml_init_done = 0;
static void* g_nvml_dev = NULL;
static nvmlDeviceGetMemoryInfo_fn p_nvmlMem = NULL;
static nvmlDeviceGetTemperature_fn p_nvmlTemp = NULL;
static nvmlDeviceGetPowerUsage_fn p_nvmlPow = NULL;
static nvmlDeviceGetUtilizationRates_fn p_nvmlUtil = NULL;
static nvmlDeviceGetCurrentClocksThrottleReasons_fn p_nvmlThrot = NULL;
static nvmlDeviceGetRunningProcs_fn p_nvmlGfxProcs = NULL;
static nvmlDeviceGetRunningProcs_fn p_nvmlCompProcs = NULL;

static void ensure_nvml(void) {
    if (g_nvml_init_done) return;
    g_nvml_init_done = 1;
    g_nvml = LoadLibraryA("nvml.dll");
    if (!g_nvml) g_nvml = LoadLibraryA("C:\\Windows\\System32\\nvml.dll");
    if (!g_nvml) return;
    nvmlInit_fn init_fn = (nvmlInit_fn)GetProcAddress(g_nvml, "nvmlInit_v2");
    if (!init_fn) init_fn = (nvmlInit_fn)GetProcAddress(g_nvml, "nvmlInit");
    nvmlDeviceGetHandleByIndex_fn dev_fn = (nvmlDeviceGetHandleByIndex_fn)GetProcAddress(g_nvml, "nvmlDeviceGetHandleByIndex_v2");
    if (!dev_fn) dev_fn = (nvmlDeviceGetHandleByIndex_fn)GetProcAddress(g_nvml, "nvmlDeviceGetHandleByIndex");
    if (!init_fn || !dev_fn || init_fn() != 0 || dev_fn(0, &g_nvml_dev) != 0) { g_nvml_dev = NULL; return; }
    p_nvmlMem   = (nvmlDeviceGetMemoryInfo_fn)GetProcAddress(g_nvml, "nvmlDeviceGetMemoryInfo");
    p_nvmlTemp  = (nvmlDeviceGetTemperature_fn)GetProcAddress(g_nvml, "nvmlDeviceGetTemperature");
    p_nvmlPow   = (nvmlDeviceGetPowerUsage_fn)GetProcAddress(g_nvml, "nvmlDeviceGetPowerUsage");
    p_nvmlUtil  = (nvmlDeviceGetUtilizationRates_fn)GetProcAddress(g_nvml, "nvmlDeviceGetUtilizationRates");
    p_nvmlThrot = (nvmlDeviceGetCurrentClocksThrottleReasons_fn)GetProcAddress(g_nvml, "nvmlDeviceGetCurrentClocksThrottleReasons");
    p_nvmlGfxProcs  = (nvmlDeviceGetRunningProcs_fn)GetProcAddress(g_nvml, "nvmlDeviceGetGraphicsRunningProcesses_v3");
    if (!p_nvmlGfxProcs) p_nvmlGfxProcs = (nvmlDeviceGetRunningProcs_fn)GetProcAddress(g_nvml, "nvmlDeviceGetGraphicsRunningProcesses_v2");
    p_nvmlCompProcs = (nvmlDeviceGetRunningProcs_fn)GetProcAddress(g_nvml, "nvmlDeviceGetComputeRunningProcesses_v3");
    if (!p_nvmlCompProcs) p_nvmlCompProcs = (nvmlDeviceGetRunningProcs_fn)GetProcAddress(g_nvml, "nvmlDeviceGetComputeRunningProcesses_v2");
}

// ============================================================================
// Persistent Core PDH Query (Hard Faults/s + Per-Disk Latency/Queue/IO/Active%)
// ============================================================================

static PDH_HQUERY   g_pdh_q = NULL;
static PDH_HCOUNTER g_pdh_page_reads = NULL;
static PDH_HCOUNTER g_pdh_disk_idle = NULL;
static PDH_HCOUNTER g_pdh_disk_sec = NULL;
static PDH_HCOUNTER g_pdh_disk_q = NULL;
static PDH_HCOUNTER g_pdh_disk_r = NULL;
static PDH_HCOUNTER g_pdh_disk_w = NULL;
static PDH_HCOUNTER group_processors;
static int g_pdh_ready = 0;

static uint8_t* g_pdh_arr_buf = NULL;
static DWORD    g_pdh_arr_cap = 0;

static PDH_FMT_COUNTERVALUE_ITEM_A* pdh_fetch_array(PDH_HCOUNTER ctr, DWORD fmt, DWORD* out_cnt) {
    *out_cnt = 0;
    if (!ctr) return NULL;
    DWORD sz = g_pdh_arr_cap;
    DWORD cnt = 0;
    PDH_STATUS st = g_pdh_arr_buf
        ? PdhGetFormattedCounterArrayA(ctr, fmt, &sz, &cnt, (PDH_FMT_COUNTERVALUE_ITEM_A*)g_pdh_arr_buf)
        : (PDH_STATUS)PDH_MORE_DATA;
    if (st == (PDH_STATUS)PDH_MORE_DATA || !g_pdh_arr_buf) {
        if (sz == 0) {
            PdhGetFormattedCounterArrayA(ctr, fmt, &sz, &cnt, NULL);
        }
        if (sz == 0 || sz > 8u * 1024u * 1024u) return NULL;
        uint8_t* nb = (uint8_t*)realloc(g_pdh_arr_buf, sz + 16384u);
        if (!nb) return NULL;
        g_pdh_arr_buf = nb;
        g_pdh_arr_cap = sz + 16384u;
        sz = g_pdh_arr_cap;
        st = PdhGetFormattedCounterArrayA(ctr, fmt, &sz, &cnt, (PDH_FMT_COUNTERVALUE_ITEM_A*)g_pdh_arr_buf);
    }
    if (st != ERROR_SUCCESS) return NULL;
    *out_cnt = cnt;
    return (PDH_FMT_COUNTERVALUE_ITEM_A*)g_pdh_arr_buf;
}

static void ensure_pdh(void) {
    if (g_pdh_ready) return;
    g_pdh_ready = 1;
    if (PdhOpenQueryA(NULL, 0, &g_pdh_q) != ERROR_SUCCESS) { g_pdh_q = NULL; return; }
    PdhAddEnglishCounterA(g_pdh_q, "\\Memory\\Page Reads/sec", 0, &g_pdh_page_reads);
    PdhAddEnglishCounterA(g_pdh_q, "\\PhysicalDisk(_Total)\\% Idle Time", 0, &g_pdh_disk_idle);
    PdhAddEnglishCounterA(g_pdh_q, "\\PhysicalDisk(*)\\Avg. Disk sec/Transfer", 0, &g_pdh_disk_sec);
    PdhAddEnglishCounterA(g_pdh_q, "\\PhysicalDisk(*)\\Current Disk Queue Length", 0, &g_pdh_disk_q);
    PdhAddEnglishCounterA(g_pdh_q, "\\PhysicalDisk(*)\\Disk Read Bytes/sec", 0, &g_pdh_disk_r);
    PdhAddEnglishCounterA(g_pdh_q, "\\PhysicalDisk(*)\\Disk Write Bytes/sec", 0, &g_pdh_disk_w);
    if(GetActiveProcessorGroupCount()>1)
        PdhAddEnglishCounterA(g_pdh_q,"\\Processor Information(*)\\% Processor Time",0,&group_processors);
    PdhCollectQueryData(g_pdh_q);
}

static void collect_pdh_metrics(ZrqFullFrame* f) {
    ensure_pdh();
    if (!g_pdh_q) return;
    if (PdhCollectQueryData(g_pdh_q) != ERROR_SUCCESS) return;
    if(group_processors) {
        DWORD count=0;
        PDH_FMT_COUNTERVALUE_ITEM_A *values=pdh_fetch_array(group_processors,PDH_FMT_DOUBLE,&count);
        fold_processors(f,values,count,GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    }

    PDH_FMT_COUNTERVALUE cv;
    if (g_pdh_page_reads && PdhGetFormattedCounterValue(g_pdh_page_reads, PDH_FMT_DOUBLE, NULL, &cv) == ERROR_SUCCESS && cv.CStatus == ERROR_SUCCESS) {
        if (cv.doubleValue > 0.0) f->hard_faults_ps = (uint64_t)cv.doubleValue;
    }
    if (g_pdh_disk_idle && PdhGetFormattedCounterValue(g_pdh_disk_idle, PDH_FMT_DOUBLE, NULL, &cv) == ERROR_SUCCESS && cv.CStatus == ERROR_SUCCESS) {
        double idle = cv.doubleValue;
        if (idle < 0.0) idle = 0.0;
        if (idle > 100.0) idle = 100.0;
        f->disk_active_permille = (uint32_t)((100.0 - idle) * 10.0 + 0.5);
    }

    DWORD item_cnt = 0;
    PDH_FMT_COUNTERVALUE_ITEM_A* items = pdh_fetch_array(g_pdh_disk_sec, PDH_FMT_DOUBLE, &item_cnt);
    if (items) {
        for (DWORD i = 0; i < item_cnt && f->disk_count < ZRQ_MAX_DISKS; ++i) {
            if (!items[i].szName || strcmp(items[i].szName, "_Total") == 0) continue;
            ZrqDiskStat* ds = &f->disks[f->disk_count++];
            memset(ds, 0, sizeof(*ds));
            snprintf(ds->label, sizeof(ds->label), "%s", items[i].szName);
            ds->disk_num = (isdigit((unsigned char)ds->label[0])) ? (uint8_t)atoi(ds->label) : 255u;
            double ms = (items[i].FmtValue.CStatus == ERROR_SUCCESS && items[i].FmtValue.doubleValue > 0.0)
                ? items[i].FmtValue.doubleValue * 1000.0 : 0.0;
            if (ms > 9999.0) ms = 9999.0;
            ds->avg_ms_x10 = (uint32_t)(ms * 10.0);
            if (ds->avg_ms_x10 > f->max_disk_ms_x10) {
                f->max_disk_ms_x10 = ds->avg_ms_x10;
                snprintf(f->busy_disk, sizeof(f->busy_disk), "%s", ds->label);
            }
        }
    }

    PDH_HCOUNTER ctrs[3] = { g_pdh_disk_q, g_pdh_disk_r, g_pdh_disk_w };
    for (int ci = 0; ci < 3; ++ci) {
        items = pdh_fetch_array(ctrs[ci], PDH_FMT_DOUBLE, &item_cnt);
        if (!items) continue;
        for (DWORD i = 0; i < item_cnt; ++i) {
            if (!items[i].szName || items[i].FmtValue.CStatus != ERROR_SUCCESS) continue;
            double v = items[i].FmtValue.doubleValue > 0.0 ? items[i].FmtValue.doubleValue : 0.0;
            for (uint32_t d = 0; d < f->disk_count; ++d) {
                if (strcmp(f->disks[d].label, items[i].szName) == 0) {
                    if (ci == 0) {
                        f->disks[d].queue_x10 = (uint32_t)(v * 10.0);
                        if (f->disks[d].queue_x10 > f->max_disk_queue_x10) {
                            f->max_disk_queue_x10 = f->disks[d].queue_x10;
                            if (f->busy_disk[0] == '\0') snprintf(f->busy_disk, sizeof(f->busy_disk), "%s", f->disks[d].label);
                        }
                    } else if (ci == 1) {
                        f->disks[d].read_kbs = (uint64_t)(v / 1024.0);
                        f->disk_total_kbs += f->disks[d].read_kbs;
                    } else {
                        f->disks[d].write_kbs = (uint64_t)(v / 1024.0);
                        f->disk_total_kbs += f->disks[d].write_kbs;
                    }
                    break;
                }
            }
        }
    }
}

// ============================================================================
// Lazy Multi-Adapter / Multi-Engine WDDM GPU PDH Collector (Visible UI / `top`)
// Strictly separates GPU Utilization (%) from GPU Memory (Dedicated/Shared)
// and NEVER reports false zeros (UNAVAILABLE vs WARMING vs OK)!
// ============================================================================

static PDH_HQUERY   g_gpu_pdh_q = NULL;
static PDH_HCOUNTER g_gpu_eng_util = NULL;
static PDH_HCOUNTER g_gpu_pmem_ded = NULL;
static PDH_HCOUNTER g_gpu_pmem_shr = NULL;
static PDH_HCOUNTER g_gpu_amem_ded = NULL;
static PDH_HCOUNTER g_gpu_amem_shr = NULL;
static int g_gpu_pdh_tried = 0;
static uint32_t g_gpu_pdh_samples = 0;

static int g_etw_user_enabled = 1;
static int g_etw_atexit_reg = 0;
static ZrqEtwSnapshot* g_etw_snap = NULL;

void zrq_probe_release_ui_queries(void) {
    zrq_etw_stop();
    if (g_gpu_pdh_q) {
        PdhCloseQuery(g_gpu_pdh_q);
        g_gpu_pdh_q = NULL;
    }
    g_gpu_eng_util = NULL;
    g_gpu_pmem_ded = NULL;
    g_gpu_pmem_shr = NULL;
    g_gpu_amem_ded = NULL;
    g_gpu_amem_shr = NULL;
    g_gpu_pdh_tried = 0;
    g_gpu_pdh_samples = 0;
}

void zrq_probe_set_etw_enabled(int enabled) {
    g_etw_user_enabled = enabled ? 1 : 0;
    if (!g_etw_user_enabled) {
        zrq_etw_stop();
    } else if (zrq_etw_get_state() == ZRQ_ETW_OFF || zrq_etw_get_state() == ZRQ_ETW_ERROR) {
        zrq_etw_start();
    }
}

int zrq_probe_get_etw_enabled(void) { return g_etw_user_enabled; }

int32_t zrq_probe_etw_connect_helper(const char* pipe_name) {
    g_etw_user_enabled = 1;
    return zrq_etw_connect_helper_pipe(pipe_name);
}

int32_t zrq_probe_etw_helper_run(uint32_t parent_pid, const uint8_t* pipe, size_t pipe_len, const uint8_t* sid, size_t sid_len) {
    if (!pipe || pipe_len == 0 || pipe_len >= 200 || !sid || sid_len == 0 || sid_len >= 120) return 2;
    char pb[208], sb[128];
    memcpy(pb, pipe, pipe_len); pb[pipe_len] = '\0';
    memcpy(sb, sid, sid_len); sb[sid_len] = '\0';
    return zrq_etw_run_helper_server(parent_pid, pb, sb);
}

int32_t zrq_probe_current_user_sid(char* out, size_t cap) {
    if (!out || cap < 16) return -1;
    out[0] = '\0';
    HANDLE hTok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hTok)) return -1;
    uint8_t buf[256];
    DWORD need = 0;
    int rc = -1;
    if (GetTokenInformation(hTok, TokenUser, buf, sizeof(buf), &need)) {
        TOKEN_USER* tu = (TOKEN_USER*)buf;
        LPSTR s = NULL;
        if (ConvertSidToStringSidA(tu->User.Sid, &s) && s) {
            snprintf(out, cap, "%s", s);
            LocalFree(s);
            rc = 0;
        }
    }
    CloseHandle(hTok);
    return rc;
}

static int ensure_gpu_pdh(void) {
    ensure_dxgi_adapters();
    if (g_gpu_pdh_q) return 1;
    if (g_gpu_pdh_tried) return 0;
    g_gpu_pdh_tried = 1;
    if (PdhOpenQueryA(NULL, 0, &g_gpu_pdh_q) != ERROR_SUCCESS) { g_gpu_pdh_q = NULL; return 0; }
    PDH_STATUS s1 = PdhAddEnglishCounterA(g_gpu_pdh_q, "\\GPU Engine(*)\\Utilization Percentage", 0, &g_gpu_eng_util);
    PdhAddEnglishCounterA(g_gpu_pdh_q, "\\GPU Process Memory(*)\\Dedicated Usage", 0, &g_gpu_pmem_ded);
    PdhAddEnglishCounterA(g_gpu_pdh_q, "\\GPU Process Memory(*)\\Shared Usage", 0, &g_gpu_pmem_shr);
    PdhAddEnglishCounterA(g_gpu_pdh_q, "\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &g_gpu_amem_ded);
    PdhAddEnglishCounterA(g_gpu_pdh_q, "\\GPU Adapter Memory(*)\\Shared Usage", 0, &g_gpu_amem_shr);
    if (s1 != ERROR_SUCCESS) {
        PdhCloseQuery(g_gpu_pdh_q);
        g_gpu_pdh_q = NULL;
        return 0;
    }
    g_gpu_pdh_samples = 0;
    return 1;
}

static void format_eng_type_label(const char* raw, char* out, size_t cap) {
    if (!raw || !raw[0]) { snprintf(out, cap, "Engine"); return; }
    if (_stricmp(raw, "3d") == 0) snprintf(out, cap, "3D");
    else if (_stricmp(raw, "copy") == 0) snprintf(out, cap, "Copy");
    else if (_strnicmp(raw, "videodecode", 11) == 0) snprintf(out, cap, "Video Decode");
    else if (_strnicmp(raw, "videoencode", 11) == 0) snprintf(out, cap, "Video Encode");
    else if (_strnicmp(raw, "videoprocessing", 15) == 0) snprintf(out, cap, "Video Proc");
    else if (_strnicmp(raw, "compute", 7) == 0) snprintf(out, cap, "Compute");
    else if (_strnicmp(raw, "gdi", 3) == 0) snprintf(out, cap, "GDI Render");
    else if (_stricmp(raw, "vr") == 0) snprintf(out, cap, "VR");
    else if (_strnicmp(raw, "legacyoverlay", 13) == 0) snprintf(out, cap, "Overlay");
    else snprintf(out, cap, "%s", raw);
}

static int parse_luid_pair(const char* s, int32_t* hi_out, uint32_t* lo_out) {
    const char* p = strstr(s, "luid_0x");
    if (!p) p = strstr(s, "LUID_0x");
    if (!p) return 0;
    p += 7;
    char* end1 = NULL;
    unsigned long hi = strtoul(p, &end1, 16);
    if (!end1 || strncmp(end1, "_0x", 3) != 0) return 0;
    char* end2 = NULL;
    unsigned long lo = strtoul(end1 + 3, &end2, 16);
    *hi_out = (int32_t)hi;
    *lo_out = (uint32_t)lo;
    return 1;
}

static int find_or_add_adapter(ZrqFullFrame* f, int32_t luid_hi, uint32_t luid_lo) {
    for (uint32_t i = 0; i < f->gpu_adapter_count; ++i) {
        if (f->gpus[i].luid_low == luid_lo && f->gpus[i].luid_high == luid_hi) return (int)i;
    }
    if (f->gpu_adapter_count >= ZRQ_MAX_GPUS) return -1;
    int idx = (int)f->gpu_adapter_count++;
    ZrqGpuAdapterInfo* ga = &f->gpus[idx];
    memset(ga, 0, sizeof(*ga));
    ga->luid_low = luid_lo;
    ga->luid_high = luid_hi;
    snprintf(ga->name, sizeof(ga->name), "GPU %d (LUID 0x%X)", idx, luid_lo);
    return idx;
}

typedef struct {
    uint32_t pid;
    uint32_t util_pm;
    uint64_t ded_bytes;
    uint64_t shr_bytes;
    uint8_t  adapter_idx;
    char     eng_name[20];
} GpuPidAgg;

#define GPU_PID_MAP_MASK 1023u

static GpuPidAgg* gpu_pid_slot(GpuPidAgg* map, uint32_t pid) {
    if (pid == 0) return NULL;
    size_t idx = (size_t)(((uint64_t)pid * 2654435761ULL) & GPU_PID_MAP_MASK);
    for (int p = 0; p < 32; ++p) {
        GpuPidAgg* s = &map[(idx + (size_t)p) & GPU_PID_MAP_MASK];
        if (s->pid == pid) return s;
        if (s->pid == 0) { s->pid = pid; s->adapter_idx = 255; return s; }
    }
    return NULL;
}

static const GpuPidAgg* gpu_pid_find(const GpuPidAgg* map, uint32_t pid) {
    if (pid == 0) return NULL;
    size_t idx = (size_t)(((uint64_t)pid * 2654435761ULL) & GPU_PID_MAP_MASK);
    for (int p = 0; p < 32; ++p) {
        const GpuPidAgg* s = &map[(idx + (size_t)p) & GPU_PID_MAP_MASK];
        if (s->pid == pid) return s;
        if (s->pid == 0) return NULL;
    }
    return NULL;
}

static void collect_gpu_pdh(ZrqFullFrame* f, GpuPidAgg* pid_map, int* out_has_pid_map) {
    *out_has_pid_map = 0;
    ensure_dxgi_adapters();
    // Seed known DXGI adapters first (preserves exact friendly names & total VRAM!)
    f->gpu_adapter_count = 0;
    for (uint32_t i = 0; i < g_dxgi_count && i < ZRQ_MAX_GPUS; ++i) {
        f->gpus[f->gpu_adapter_count++] = g_dxgi_adapters[i];
    }

    if (!ensure_gpu_pdh()) {
        f->gpu_pdh_state = ZRQ_GPU_STATE_UNAVAILABLE;
        return;
    }
    if (PdhCollectQueryData(g_gpu_pdh_q) != ERROR_SUCCESS) {
        f->gpu_pdh_state = ZRQ_GPU_STATE_UNAVAILABLE;
        return;
    }
    g_gpu_pdh_samples++;
    if (g_gpu_pdh_samples < 2) {
        // Rate counters require 2 samples — explicitly mark WARMING instead of emitting false zeros!
        f->gpu_pdh_state = ZRQ_GPU_STATE_WARMING;
        return;
    }

    memset(pid_map, 0, (GPU_PID_MAP_MASK + 1) * sizeof(GpuPidAgg));
    *out_has_pid_map = 1;
    f->gpu_pdh_state = ZRQ_GPU_STATE_OK;
    f->gpu_tuple_count = 0;

    // Track per-(adapter, eng_id) summed utilization across ALL PIDs!
    typedef struct {
        uint8_t  adapter_idx;
        uint8_t  eng_id;
        uint32_t sum_pm;
        char     eng_label[20];
    } EngSum;
    EngSum eng_sums[256];
    uint32_t eng_sum_cnt = 0;

    DWORD cnt = 0;
    PDH_FMT_COUNTERVALUE_ITEM_A* items = pdh_fetch_array(g_gpu_eng_util, PDH_FMT_DOUBLE, &cnt);
    if (items) {
        for (DWORD i = 0; i < cnt; ++i) {
            if (!items[i].szName) continue;
            if (items[i].FmtValue.CStatus != ERROR_SUCCESS && items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            double pct = items[i].FmtValue.doubleValue;
            if (pct <= 0.001) continue;
            if (pct > 100.0) pct = 100.0;
            uint32_t pm = (uint32_t)(pct * 10.0 + 0.5);
            if (pm == 0) continue;

            const char* nm = items[i].szName;
            if (strncmp(nm, "pid_", 4) != 0) continue;
            uint32_t pid = (uint32_t)strtoul(nm + 4, NULL, 10);
            int32_t lhi = 0; uint32_t llo = 0;
            if (!parse_luid_pair(nm, &lhi, &llo)) continue;
            int aidx = find_or_add_adapter(f, lhi, llo);
            if (aidx < 0) continue;
            f->gpus[aidx].active = 1;

            uint32_t eng_id = 0;
            const char* pe = strstr(nm, "_eng_");
            if (pe) eng_id = (uint32_t)strtoul(pe + 5, NULL, 10);
            const char* pt = strstr(nm, "_engtype_");
            char elabel[20] = "Engine";
            if (pt) format_eng_type_label(pt + 9, elabel, sizeof(elabel));

            // 1. Accumulate adapter-engine sum across all PIDs (exact WDDM engine total!)
            int found_e = -1;
            for (uint32_t k = 0; k < eng_sum_cnt; ++k) {
                if (eng_sums[k].adapter_idx == (uint8_t)aidx && eng_sums[k].eng_id == (uint8_t)eng_id) {
                    found_e = (int)k; break;
                }
            }
            if (found_e < 0 && eng_sum_cnt < 256) {
                found_e = (int)eng_sum_cnt++;
                eng_sums[found_e].adapter_idx = (uint8_t)aidx;
                eng_sums[found_e].eng_id = (uint8_t)eng_id;
                eng_sums[found_e].sum_pm = 0;
                snprintf(eng_sums[found_e].eng_label, sizeof(eng_sums[found_e].eng_label), "%s", elabel);
            }
            if (found_e >= 0) {
                eng_sums[found_e].sum_pm += pm;
                if (eng_sums[found_e].sum_pm > 1000) eng_sums[found_e].sum_pm = 1000;
            }

            // 2. Per-PID max utilization across engines + dominant engine label (exact Taskmgr formula!)
            GpuPidAgg* pa = gpu_pid_slot(pid_map, pid);
            if (pa && pm > pa->util_pm) {
                pa->util_pm = pm;
                pa->adapter_idx = (uint8_t)aidx;
                snprintf(pa->eng_name, sizeof(pa->eng_name), "%s", elabel);
            }

            // 3. Record exact (pid, adapter, eng_id, util_pm) tuple for multi-engine grouped app summation!
            if (f->gpu_tuple_count < ZRQ_MAX_GPU_TUPLES) {
                ZrqGpuPidEng* tup = &f->gpu_tuples[f->gpu_tuple_count++];
                tup->pid = pid;
                tup->adapter_idx = (uint8_t)aidx;
                tup->eng_key = (uint16_t)(((uint16_t)aidx << 8) | (uint16_t)(eng_id & 0xFFu));
                tup->util_permille = (uint16_t)(pm > 1000 ? 1000 : pm);
                snprintf(tup->eng_name, sizeof(tup->eng_name), "%s", elabel);
            }
        }
    }

    // Roll up per-engine sums into per-adapter stats & overall WDDM system GPU %
    uint32_t sys_gpu_max = 0;
    for (uint32_t k = 0; k < eng_sum_cnt; ++k) {
        ZrqGpuAdapterInfo* ga = &f->gpus[eng_sums[k].adapter_idx];
        uint32_t v = eng_sums[k].sum_pm;
        if (v > ga->util_permille) {
            ga->util_permille = v;
            snprintf(ga->dominant_eng, sizeof(ga->dominant_eng), "%s", eng_sums[k].eng_label);
        }
        if (strcmp(eng_sums[k].eng_label, "3D") == 0 && v > ga->eng_3d_pm) ga->eng_3d_pm = v;
        else if (strcmp(eng_sums[k].eng_label, "Copy") == 0 && v > ga->eng_copy_pm) ga->eng_copy_pm = v;
        else if (strcmp(eng_sums[k].eng_label, "Video Decode") == 0 && v > ga->eng_viddec_pm) ga->eng_viddec_pm = v;
        else if (strcmp(eng_sums[k].eng_label, "Video Encode") == 0 && v > ga->eng_videnc_pm) ga->eng_videnc_pm = v;
        else if (strcmp(eng_sums[k].eng_label, "Compute") == 0 && v > ga->eng_compute_pm) ga->eng_compute_pm = v;
    }
    for (uint32_t a = 0; a < f->gpu_adapter_count; ++a) {
        if (!f->gpus[a].is_software && f->gpus[a].util_permille > sys_gpu_max) {
            sys_gpu_max = f->gpus[a].util_permille;
        }
    }
    f->gpu_wddm_permille = sys_gpu_max;

    // Collect WDDM GPU Process Memory (Dedicated + Shared) across all adapters!
    items = pdh_fetch_array(g_gpu_pmem_ded, PDH_FMT_LARGE, &cnt);
    if (items) {
        for (DWORD i = 0; i < cnt; ++i) {
            if (!items[i].szName || items[i].FmtValue.CStatus != ERROR_SUCCESS) continue;
            if (strncmp(items[i].szName, "pid_", 4) != 0 || items[i].FmtValue.largeValue <= 0) continue;
            uint32_t pid = (uint32_t)strtoul(items[i].szName + 4, NULL, 10);
            GpuPidAgg* pa = gpu_pid_slot(pid_map, pid);
            if (pa) pa->ded_bytes += (uint64_t)items[i].FmtValue.largeValue;
        }
    }
    items = pdh_fetch_array(g_gpu_pmem_shr, PDH_FMT_LARGE, &cnt);
    if (items) {
        for (DWORD i = 0; i < cnt; ++i) {
            if (!items[i].szName || items[i].FmtValue.CStatus != ERROR_SUCCESS) continue;
            if (strncmp(items[i].szName, "pid_", 4) != 0 || items[i].FmtValue.largeValue <= 0) continue;
            uint32_t pid = (uint32_t)strtoul(items[i].szName + 4, NULL, 10);
            GpuPidAgg* pa = gpu_pid_slot(pid_map, pid);
            if (pa) pa->shr_bytes += (uint64_t)items[i].FmtValue.largeValue;
        }
    }

    // Collect WDDM GPU Adapter Memory (Dedicated + Shared)
    items = pdh_fetch_array(g_gpu_amem_ded, PDH_FMT_LARGE, &cnt);
    if (items) {
        for (DWORD i = 0; i < cnt; ++i) {
            if (!items[i].szName || items[i].FmtValue.CStatus != ERROR_SUCCESS) continue;
            int32_t lhi = 0; uint32_t llo = 0;
            if (!parse_luid_pair(items[i].szName, &lhi, &llo)) continue;
            int aidx = find_or_add_adapter(f, lhi, llo);
            if (aidx >= 0 && items[i].FmtValue.largeValue >= 0) {
                f->gpus[aidx].dedicated_used_mb = (uint64_t)items[i].FmtValue.largeValue / (1024ULL * 1024ULL);
            }
        }
    }
    items = pdh_fetch_array(g_gpu_amem_shr, PDH_FMT_LARGE, &cnt);
    if (items) {
        for (DWORD i = 0; i < cnt; ++i) {
            if (!items[i].szName || items[i].FmtValue.CStatus != ERROR_SUCCESS) continue;
            int32_t lhi = 0; uint32_t llo = 0;
            if (!parse_luid_pair(items[i].szName, &lhi, &llo)) continue;
            int aidx = find_or_add_adapter(f, lhi, llo);
            if (aidx >= 0 && items[i].FmtValue.largeValue >= 0) {
                f->gpus[aidx].shared_used_mb = (uint64_t)items[i].FmtValue.largeValue / (1024ULL * 1024ULL);
            }
        }
    }
}

// ============================================================================
// Friendly App Name Cache (PE FileDescription / ProductName + Curated System Names)
// ============================================================================

typedef struct {
    uint64_t hash;
    char     exe_path[260];
    char     app_name[80];
    int      used;
} ExeNameSlot;

#define EXE_CACHE_MASK 255u
static ExeNameSlot g_exe_name_cache[EXE_CACHE_MASK + 1];

static uint64_t fnv1a_ci(const char* s) {
    uint64_t h = 14695981039346656037ULL;
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c >= 'A' && c <= 'Z') c += 32;
        h ^= c; h *= 1099511628211ULL;
    }
    return h;
}

static void strip_exe_fallback(const char* raw, char* out, size_t cap) {
    snprintf(out, cap, "%s", raw);
    size_t n = strlen(out);
    if (n > 4 && _stricmp(out + n - 4, ".exe") == 0) out[n - 4] = '\0';
}

static int lookup_curated_app_name(const char* proc_name, char* out, size_t cap) {
    static const struct { const char* exe; const char* friendly; } kKnown[] = {
        { "System",                  "System" },
        { "System Idle",             "System Idle Process" },
        { "Registry",                "Registry" },
        { "MemCompression",          "Memory Compression" },
        { "dwm.exe",                 "Desktop Window Manager" },
        { "csrss.exe",               "Client Server Runtime Process" },
        { "explorer.exe",            "Windows Explorer" },
        { "svchost.exe",             "Service Host" },
        { "MsMpEng.exe",             "Microsoft Defender Antivirus" },
        { "SearchHost.exe",          "Windows Search" },
        { "SearchIndexer.exe",       "Windows Search Indexer" },
        { "WidgetBoard.exe",         "Windows Widgets" },
        { "Widgets.exe",             "Windows Widgets" },
        { "StartMenuExperienceHost.exe", "Start" },
        { "ShellExperienceHost.exe", "Windows Shell Experience Host" },
        { "PhoneExperienceHost.exe", "Phone Link" },
        { "LockApp.exe",             "Windows Lock Screen" },
        { "SystemSettings.exe",      "Windows Settings" },
        { "ApplicationFrameHost.exe","Application Frame Host" },
        { "SecurityHealthSystray.exe","Windows Security" },
        { "Taskmgr.exe",             "Windows Task Manager" },
        { "RuntimeBroker.exe",       "Runtime Broker" },
        { "conhost.exe",             "Console Window Host" },
        { "TextInputHost.exe",       "Windows Input Experience" },
        { "audiodg.exe",             "Windows Audio Graph Isolation" },
        { "fontdrvhost.exe",         "Usermode Font Driver Host" },
        { "sihost.exe",              "Shell Infrastructure Host" },
        { "ctfmon.exe",              "CTF Loader" },
        { "dllhost.exe",             "COM Surrogate" },
        { "WmiPrvSE.exe",            "WMI Provider Host" },
        { "wallpaper64.exe",         "Wallpaper Engine" },
        { "wallpaper32.exe",         "Wallpaper Engine" },
        { "zrq-find-svc.exe",        "ZeroRequiem Search Service" },
        { "zrq-find.exe",            "ZeroRequiem Search CLI" },
        { "zrq-ui.exe",              "ZeroRequiem Instant Search" },
        { "zrq-gov.exe",             "ZeroRequiem Resource Governor" },
        { "zrq-gov-tray.exe",        "Requiem Task Manager" },
        { "zrq-jit.exe",             "ZeroRequiem JIT Broker" },
        { "zrq-jit-svc.exe",         "ZeroRequiem JIT Admin Service" },
        { "ThothTerminal.exe",       "Thoth Terminal" },
        { "Antigravity.exe",         "Antigravity" },
        { "Codex.exe",               "Codex" },
        { "OpenCode.exe",            "OpenCode" },
        { "Code.exe",                "Visual Studio Code" },
        { "msedge.exe",              "Microsoft Edge" },
        { "msedgewebview2.exe",      "Microsoft Edge WebView2" },
        { "chrome.exe",              "Google Chrome" },
        { "firefox.exe",             "Mozilla Firefox" },
        { "Discord.exe",             "Discord" },
        { "steam.exe",               "Steam" },
        { "steamwebhelper.exe",      "Steam Client WebHelper" },
        { "pwsh.exe",                "PowerShell 7" },
        { "powershell.exe",          "Windows PowerShell" },
        { "WindowsTerminal.exe",     "Windows Terminal" },
        { "cmd.exe",                 "Command Prompt" },
    };
    for (size_t i = 0; i < sizeof(kKnown) / sizeof(kKnown[0]); ++i) {
        if (_stricmp(proc_name, kKnown[i].exe) == 0) {
            snprintf(out, cap, "%s", kKnown[i].friendly);
            return 1;
        }
    }
    return 0;
}

static int query_pe_version_desc(const char* exe_path, char* out, size_t cap) {
    if (!exe_path || !exe_path[0]) return 0;
    WCHAR wp[260];
    if (MultiByteToWideChar(CP_UTF8, 0, exe_path, -1, wp, 259) <= 0) return 0;
    DWORD dummy = 0;
    DWORD vsz = GetFileVersionInfoSizeW(wp, &dummy);
    if (vsz == 0 || vsz > 2 * 1024 * 1024) return 0;
    void* vbuf = malloc(vsz);
    if (!vbuf) return 0;
    int ok = 0;
    if (GetFileVersionInfoW(wp, 0, vsz, vbuf)) {
        struct { WORD lang; WORD cp; } *trans = NULL;
        UINT tlen = 0;
        WORD lang = 0x0409, cp = 0x04B0;
        if (VerQueryValueW(vbuf, L"\\VarFileInfo\\Translation", (LPVOID*)&trans, &tlen) && trans && tlen >= 4) {
            lang = trans[0].lang;
            cp = trans[0].cp;
        }
        static const WCHAR* kFields[2] = { L"FileDescription", L"ProductName" };
        for (int fi = 0; fi < 2 && !ok; ++fi) {
            WCHAR qpath[128];
            _snwprintf(qpath, 127, L"\\StringFileInfo\\%04x%04x\\%ls", lang, cp, kFields[fi]);
            WCHAR* val = NULL;
            UINT vlen = 0;
            if (!VerQueryValueW(vbuf, qpath, (LPVOID*)&val, &vlen) || !val || vlen <= 1) {
                _snwprintf(qpath, 127, L"\\StringFileInfo\\040904b0\\%ls", kFields[fi]);
                VerQueryValueW(vbuf, qpath, (LPVOID*)&val, &vlen);
            }
            if (val && vlen > 1) {
                char u8[128] = "";
                int n = WideCharToMultiByte(CP_UTF8, 0, val, -1, u8, sizeof(u8) - 1, NULL, NULL);
                if (n > 1) {
                    char* s = u8;
                    while (*s == ' ' || *s == '\t') s++;
                    size_t sl = strlen(s);
                    while (sl > 0 && (s[sl - 1] == ' ' || s[sl - 1] == '\t')) s[--sl] = '\0';
                    if (sl >= 2 &&
                        _stricmp(s, "Application") != 0 &&
                        _stricmp(s, "TODO: <File description>") != 0 &&
                        _stricmp(s, "Microsoft Windows") != 0 &&
                        _stricmp(s, "Windows") != 0 &&
                        strstr(s, "Operating System") == NULL) {
                        snprintf(out, cap, "%s", s);
                        ok = 1;
                    }
                }
            }
        }
    }
    free(vbuf);
    return ok;
}

static void resolve_friendly_app_name(const char* proc_name, const char* exe_path, char* out, size_t cap) {
    if (lookup_curated_app_name(proc_name, out, cap)) return;
    if (exe_path && exe_path[0]) {
        uint64_t h = fnv1a_ci(exe_path);
        size_t idx = (size_t)(h & EXE_CACHE_MASK);
        for (int p = 0; p < 8; ++p) {
            ExeNameSlot* s = &g_exe_name_cache[(idx + (size_t)p) & EXE_CACHE_MASK];
            if (s->used && s->hash == h && _stricmp(s->exe_path, exe_path) == 0) {
                snprintf(out, cap, "%s", s->app_name);
                return;
            }
            if (!s->used) {
                s->used = 1;
                s->hash = h;
                snprintf(s->exe_path, sizeof(s->exe_path), "%s", exe_path);
                if (!query_pe_version_desc(exe_path, s->app_name, sizeof(s->app_name))) {
                    strip_exe_fallback(proc_name, s->app_name, sizeof(s->app_name));
                }
                snprintf(out, cap, "%s", s->app_name);
                return;
            }
        }
        if (query_pe_version_desc(exe_path, out, cap)) return;
    }
    strip_exe_fallback(proc_name, out, cap);
}

// ============================================================================
// Visible Top-Level Window Map (Distinguishes Desktop Apps vs Background Procs)
// ============================================================================

typedef struct {
    uint32_t pid;
    char     title[96];
} WinPidSlot;

#define WIN_MAP_MASK 255u
static WinPidSlot g_win_map[WIN_MAP_MASK + 1];

static BOOL CALLBACK enum_visible_win_cb(HWND hwnd, LPARAM lp) {
    (void)lp;
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != NULL) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return TRUE;
    int tlen = GetWindowTextLengthW(hwnd);
    if (tlen <= 0) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid <= 4) return TRUE;

    size_t idx = (size_t)(((uint64_t)pid * 2654435761ULL) & WIN_MAP_MASK);
    for (int p = 0; p < 16; ++p) {
        WinPidSlot* s = &g_win_map[(idx + (size_t)p) & WIN_MAP_MASK];
        if (s->pid == pid) return TRUE; // already captured primary window title for this PID
        if (s->pid == 0) {
            WCHAR wt[96];
            int n = GetWindowTextW(hwnd, wt, 95);
            if (n > 0) {
                s->pid = pid;
                WideCharToMultiByte(CP_UTF8, 0, wt, -1, s->title, sizeof(s->title) - 1, NULL, NULL);
            }
            return TRUE;
        }
    }
    return TRUE;
}

static const char* find_win_title_for_pid(uint32_t pid) {
    if (pid <= 4) return NULL;
    size_t idx = (size_t)(((uint64_t)pid * 2654435761ULL) & WIN_MAP_MASK);
    for (int p = 0; p < 16; ++p) {
        const WinPidSlot* s = &g_win_map[(idx + (size_t)p) & WIN_MAP_MASK];
        if (s->pid == pid) return s->title;
        if (s->pid == 0) return NULL;
    }
    return NULL;
}

// ============================================================================
// Delta Tracking Caches (Per-Core CPU, Net RX/TX + Link%, Per-PID CPU/IO/Path/Eco)
// ============================================================================

typedef struct { int64_t idle; int64_t kernel; int64_t user; } CoreTimes;
static CoreTimes g_prev_cores[64];
static uint32_t  g_prev_core_cnt = 0;
static uint64_t  g_prev_net_rx = 0;
static uint64_t  g_prev_net_tx = 0;
static uint64_t  g_prev_tcp_retrans = 0;
static uint64_t  g_prev_sample_ms = 0;

typedef BOOL (WINAPI *GetProcessInformation_fn)(HANDLE, int, LPVOID, DWORD);
static GetProcessInformation_fn g_pGetProcInfo = NULL;
static int g_proc_info_init = 0;

typedef struct {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
} ZRQ_POWER_THROTTLING_STATE;

static int detect_eco_mode(HANDLE hp) {
    if (!hp) return 0;
    if (!g_proc_info_init) {
        g_proc_info_init = 1;
        HMODULE hk = GetModuleHandleA("kernel32.dll");
        if (hk) g_pGetProcInfo = (GetProcessInformation_fn)GetProcAddress(hk, "GetProcessInformation");
    }
    if (g_pGetProcInfo) {
        ZRQ_POWER_THROTTLING_STATE pts;
        memset(&pts, 0, sizeof(pts));
        pts.Version = 1;
        // ProcessPowerThrottling = 4, PROCESS_POWER_THROTTLING_EXECUTION_SPEED = 1
        if (g_pGetProcInfo(hp, 4, &pts, sizeof(pts))) {
            if ((pts.ControlMask & 1u) && (pts.StateMask & 1u)) return 1;
        }
    }
    return (GetPriorityClass(hp) == IDLE_PRIORITY_CLASS) ? 1 : 0;
}

typedef struct {
    uint32_t pid;
    uint64_t create_time;
    uint64_t cpu_100ns;
    uint64_t io_read;
    uint64_t io_write;
    uint32_t page_faults;
    uint32_t gen;
    uint32_t meta_checked;
    uint32_t cached_flags; // ZRQ_PFLAG_ECO_MODE | ZRQ_PFLAG_PROTECTED
    char     exe_path[260];
    char     app_name[80];
} ProcPrevSlot;

#define PROC_CACHE_MASK 2047u
static ProcPrevSlot g_proc_cache[PROC_CACHE_MASK + 1];
static uint32_t g_proc_gen = 1;

static void refresh_slot_meta(ProcPrevSlot* s, uint32_t pid, const char* pname, uint32_t flags) {
    if (!(flags & ZRQ_CAP_EXE)) return;
    if (s->meta_checked && (g_proc_gen % 15u != 0)) return; // refresh EcoQoS periodically without per-tick OpenProcess!
    if (pid <= 4) {
        s->cached_flags = ZRQ_PFLAG_PROTECTED;
        resolve_friendly_app_name(pname, "", s->app_name, sizeof(s->app_name));
        s->meta_checked = 1;
        return;
    }
    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (hp) {
        if (!s->meta_checked) {
            WCHAR wp[260]; DWORD n = 259;
            if (QueryFullProcessImageNameW(hp, 0, wp, &n)) {
                WideCharToMultiByte(CP_UTF8, 0, wp, -1, s->exe_path, sizeof(s->exe_path) - 1, NULL, NULL);
            }
            resolve_friendly_app_name(pname, s->exe_path, s->app_name, sizeof(s->app_name));
            // Probe non-elevated terminate permission ONCE per (PID, CreateTime)
            HANDLE ht = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            if (ht) { CloseHandle(ht); s->cached_flags &= ~ZRQ_PFLAG_PROTECTED; }
            else { s->cached_flags |= ZRQ_PFLAG_PROTECTED; }
        }
        if (detect_eco_mode(hp)) s->cached_flags |= ZRQ_PFLAG_ECO_MODE;
        else s->cached_flags &= ~ZRQ_PFLAG_ECO_MODE;
        CloseHandle(hp);
    } else if (!s->meta_checked) {
        s->cached_flags = ZRQ_PFLAG_PROTECTED;
        resolve_friendly_app_name(pname, "", s->app_name, sizeof(s->app_name));
    }
    s->meta_checked = 1;
}

static ProcPrevSlot* proc_cache_get(uint32_t pid, uint64_t ctime, const char* pname, uint32_t flags) {
    size_t idx = (size_t)(((uint64_t)pid * 2654435761ULL) & PROC_CACHE_MASK);
    for (int p = 0; p < 16; ++p) {
        ProcPrevSlot* s = &g_proc_cache[(idx + (size_t)p) & PROC_CACHE_MASK];
        if (s->pid == pid && s->create_time == ctime) {
            refresh_slot_meta(s, pid, pname, flags);
            return s;
        }
        if (s->pid == 0 || s->gen + 4 < g_proc_gen) {
            memset(s, 0, sizeof(*s));
            s->pid = pid;
            s->create_time = ctime;
            refresh_slot_meta(s, pid, pname, flags);
            return s;
        }
    }
    return NULL;
}

static int g_pagefiles_cached = 0;
static uint64_t g_cached_pf_c = 0, g_cached_pf_d = 0;

static void check_pagefiles(uint64_t* on_c, uint64_t* on_d) {
    if (g_pagefiles_cached) { *on_c = g_cached_pf_c; *on_d = g_cached_pf_d; return; }
    g_pagefiles_cached = 1;
    g_cached_pf_c = 0; g_cached_pf_d = 0;
    HKEY hKey = NULL;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        char buf[2048]; DWORD sz = sizeof(buf) - 2, ty = 0;
        if (RegQueryValueExA(hKey, "ExistingPageFiles", NULL, &ty, (LPBYTE)buf, &sz) == ERROR_SUCCESS && sz > 0) {
            buf[sz] = '\0'; buf[sz + 1] = '\0';
            const char* p = buf;
            while (*p) {
                if (strstr(p, "C:\\pagefile.sys") || strstr(p, "c:\\pagefile.sys")) g_cached_pf_c = 1;
                if (strstr(p, "D:\\pagefile.sys") || strstr(p, "d:\\pagefile.sys")) g_cached_pf_d = 1;
                p += strlen(p) + 1;
                if (ty != REG_MULTI_SZ) break;
            }
        }
        RegCloseKey(hKey);
    }
    *on_c = g_cached_pf_c; *on_d = g_cached_pf_d;
}

static void collect_per_core_cpu(ZrqFullFrame* f) {
    // Use the existing PDH query for multi-group machines. A partial group
    // would understate system pressure when another group is saturated.
    if(GetActiveProcessorGroupCount()>1) return;
    SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION sppi[64];
    ULONG ret_len = 0;
    if (NtQuerySystemInformation(SystemProcessorPerformanceInformation, sppi, sizeof(sppi), &ret_len) != 0) return;
    uint32_t cnt = (uint32_t)(ret_len / sizeof(SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION));
    if (cnt > 64) return;
    f->core_count = cnt;

    uint64_t sum_busy = 0, sum_tot = 0;
    for (uint32_t i = 0; i < cnt; ++i) {
        int64_t idl = sppi[i].IdleTime.QuadPart;
        int64_t krn = sppi[i].KernelTime.QuadPart;
        int64_t usr = sppi[i].UserTime.QuadPart;
        if (g_prev_core_cnt == cnt) {
            int64_t d_idl = idl - g_prev_cores[i].idle;
            int64_t d_tot = (krn - g_prev_cores[i].kernel) + (usr - g_prev_cores[i].user);
            if (d_tot > 0) {
                int64_t d_busy = d_tot > d_idl ? (d_tot - d_idl) : 0;
                uint32_t pm = (uint32_t)((d_busy * 1000LL) / d_tot);
                if (pm > 1000) pm = 1000;
                f->core_permille[i] = pm;
                sum_busy += (uint64_t)d_busy;
                sum_tot += (uint64_t)d_tot;
            }
        }
        g_prev_cores[i].idle = idl;
        g_prev_cores[i].kernel = krn;
        g_prev_cores[i].user = usr;
    }
    g_prev_core_cnt = cnt;
    if (sum_tot > 0) f->cpu_total_permille = (uint32_t)((sum_busy * 1000ULL) / sum_tot);
}

static void collect_net_rates(ZrqFullFrame* f, uint64_t dt_ms) {
    PMIB_IF_TABLE2 tbl = NULL;
    if (GetIfTable2(&tbl) != NO_ERROR || !tbl) return;
    uint64_t rx = 0, tx = 0, link_bps = 0;
    for (ULONG i = 0; i < tbl->NumEntries; ++i) {
        const MIB_IF_ROW2* r = &tbl->Table[i];
        if (r->OperStatus != IfOperStatusUp) continue;
        if (r->Type == IF_TYPE_SOFTWARE_LOOPBACK || r->Type == IF_TYPE_TUNNEL) continue;
        if (!r->InterfaceAndOperStatusFlags.HardwareInterface) continue;
        rx += r->InOctets;
        tx += r->OutOctets;
        uint64_t spd = r->ReceiveLinkSpeed > r->TransmitLinkSpeed ? r->ReceiveLinkSpeed : r->TransmitLinkSpeed;
        if (spd > 0 && spd < 1000000000000ULL) link_bps += spd;
    }
    FreeMibTable(tbl);
    f->net_link_bps = link_bps;
    if (g_prev_net_rx > 0 && dt_ms > 0) {
        uint64_t drx = rx >= g_prev_net_rx ? (rx - g_prev_net_rx) : 0;
        uint64_t dtx = tx >= g_prev_net_tx ? (tx - g_prev_net_tx) : 0;
        f->net_rx_kbs = (drx * 1000ULL) / (dt_ms * 1024ULL);
        f->net_tx_kbs = (dtx * 1000ULL) / (dt_ms * 1024ULL);
        if (link_bps > 0) {
            uint64_t bps = ((drx + dtx) * 8000ULL) / dt_ms;
            uint64_t pm = (bps * 1000ULL) / link_bps;
            f->net_util_permille = pm > 1000 ? 1000 : (uint32_t)pm;
        }
    }
    g_prev_net_rx = rx;
    g_prev_net_tx = tx;
}

static char g_top_handle_name[128] = "none";
static char g_top_commit_name[128] = "none";

// Standard NT SystemProcessInformation layout (exact Win64 offsets)
typedef struct _ZRQ_SPI {
    ULONG NextEntryOffset;
    ULONG NumberOfThreads;
    LARGE_INTEGER WorkingSetPrivateSize; // Active Private Working Set (Taskmgr Processes "Memory"!)
    ULONG HardFaultCount;
    ULONG NumberOfThreadsHighWatermark;
    ULONGLONG CycleTime;
    LARGE_INTEGER CreateTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER KernelTime;
    UNICODE_STRING ImageName;
    LONG BasePriority;
    HANDLE UniqueProcessId;
    HANDLE InheritedFromUniqueProcessId;
    ULONG HandleCount;
    ULONG SessionId;
    ULONG_PTR UniqueProcessKey;
    SIZE_T PeakVirtualSize;
    SIZE_T VirtualSize;
    ULONG PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
    SIZE_T PrivatePageCount;
    LARGE_INTEGER ReadOperationCount;
    LARGE_INTEGER WriteOperationCount;
    LARGE_INTEGER OtherOperationCount;
    LARGE_INTEGER ReadTransferCount;
    LARGE_INTEGER WriteTransferCount;
    LARGE_INTEGER OtherTransferCount;
} ZRQ_SPI;

static uint8_t* g_spi_buf = NULL;
static ULONG    g_spi_cap = 0;
static uint8_t* g_tcp_buf = NULL;
static DWORD    g_tcp_cap = 0;

typedef struct { uint32_t pid; uint32_t cnt; } TcpPidSlot;
#define TCP_MAP_MASK 2047u

static void tcp_map_inc(TcpPidSlot* m, uint32_t pid) {
    if (pid == 0) return;
    size_t idx = (size_t)(((uint64_t)pid * 2654435761ULL) & TCP_MAP_MASK);
    for (int p = 0; p < 32; ++p) {
        TcpPidSlot* s = &m[(idx + (size_t)p) & TCP_MAP_MASK];
        if (s->pid == pid) { s->cnt++; return; }
        if (s->pid == 0) { s->pid = pid; s->cnt = 1; return; }
    }
}

static uint32_t tcp_map_get(const TcpPidSlot* m, uint32_t pid) {
    if (pid == 0) return 0;
    size_t idx = (size_t)(((uint64_t)pid * 2654435761ULL) & TCP_MAP_MASK);
    for (int p = 0; p < 32; ++p) {
        const TcpPidSlot* s = &m[(idx + (size_t)p) & TCP_MAP_MASK];
        if (s->pid == pid) return s->cnt;
        if (s->pid == 0) return 0;
    }
    return 0;
}

static int query_spi_buffer(void) {
    if (!g_spi_buf) { g_spi_cap = 512 * 1024; g_spi_buf = (uint8_t*)malloc(g_spi_cap); }
    ULONG need = 0;
    NTSTATUS st = (NTSTATUS)0xC0000004L;
    for (int tries = 0; tries < 5 && g_spi_buf; ++tries) {
        st = NtQuerySystemInformation(SystemProcessInformation, g_spi_buf, g_spi_cap, &need);
        if (st == 0) return 1;
        if ((ULONG)st == 0xC0000004u) {
            ULONG ncap = need > g_spi_cap ? need + 131072u : g_spi_cap * 2;
            uint8_t* nb = (uint8_t*)realloc(g_spi_buf, ncap);
            if (!nb) return 0;
            g_spi_buf = nb; g_spi_cap = ncap;
        } else return 0;
    }
    return 0;
}

int32_t zrq_probe_capture_full_ex(ZrqFullFrame* frame_out, ZrqProcInfo* procs_out, uint32_t max_procs, uint32_t flags) {
    if (!frame_out) return -1;
    LARGE_INTEGER qf, qt0, qt1;
    QueryPerformanceFrequency(&qf);
    QueryPerformanceCounter(&qt0);

    memset(frame_out, 0, sizeof(*frame_out));

    // Trigger non-blocking ETW kernel buffer flush at the START of the tick so the consumer thread
    // drains the buffer in parallel while PDH/GPU/NVML run (~24ms) — zero extra wait, zero 0/2x beat jitter!
    if ((flags & ZRQ_CAP_ETW_IONET) && g_etw_user_enabled && zrq_etw_get_state() == ZRQ_ETW_ACTIVE) {
        zrq_etw_flush();
    }

    uint64_t now_ms = GetTickCount64();
    uint64_t dt_ms = (g_prev_sample_ms > 0 && now_ms > g_prev_sample_ms) ? (now_ms - g_prev_sample_ms) : 0;
    frame_out->ts_ms = now_ms;
    frame_out->tick_gap_ms = dt_ms;
    g_prev_sample_ms = now_ms;

    ZrqRawSample* out = &frame_out->sys;
    out->uptime_sec = now_ms / 1000ULL;

    MEMORYSTATUSEX ms; ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        out->ram_total_mb = ms.ullTotalPhys / (1024ULL * 1024ULL);
        out->ram_avail_mb = ms.ullAvailPhys / (1024ULL * 1024ULL);
    }
    PERFORMANCE_INFORMATION pi; pi.cb = sizeof(pi);
    if (GetPerformanceInfo(&pi, sizeof(pi))) {
        uint64_t page_sz = (uint64_t)pi.PageSize;
        out->commit_used_mb = ((uint64_t)pi.CommitTotal * page_sz) / (1024ULL * 1024ULL);
        out->commit_limit_mb = ((uint64_t)pi.CommitLimit * page_sz) / (1024ULL * 1024ULL);
        out->nonpaged_pool_mb = ((uint64_t)pi.KernelNonpaged * page_sz) / (1024ULL * 1024ULL);
        out->paged_pool_mb = ((uint64_t)pi.KernelPaged * page_sz) / (1024ULL * 1024ULL);
        out->proc_count = pi.ProcessCount;
        out->thread_count = pi.ThreadCount;
        out->handle_count = pi.HandleCount;
    }

    MIB_TCPSTATS tcp;
    if (GetTcpStatistics(&tcp) == NO_ERROR) {
        out->tcp_out_segs = tcp.dwOutSegs;
        out->tcp_retrans_segs = tcp.dwRetransSegs;
        out->tcp_attempt_fails = tcp.dwAttemptFails;
        out->tcp_curr_estab = tcp.dwCurrEstab;
        if (g_prev_tcp_retrans > 0 && dt_ms > 0 && tcp.dwRetransSegs >= g_prev_tcp_retrans) {
            frame_out->tcp_retrans_ps_x10 = (uint32_t)(((uint64_t)(tcp.dwRetransSegs - g_prev_tcp_retrans) * 10000ULL) / dt_ms);
        }
        g_prev_tcp_retrans = tcp.dwRetransSegs;
    }
    check_pagefiles(&out->pagefile_on_c, &out->pagefile_on_d);

    collect_per_core_cpu(frame_out);
    collect_net_rates(frame_out, dt_ms);
    collect_pdh_metrics(frame_out);

    // Multi-adapter, multi-engine WDDM GPU telemetry (ONLY when requested by visible UI or `top`!)
    GpuPidAgg gpu_pid_map[GPU_PID_MAP_MASK + 1];
    int has_gpu_pid_map = 0;
    if (flags & ZRQ_CAP_GPU_PROCS) {
        collect_gpu_pdh(frame_out, gpu_pid_map, &has_gpu_pid_map);
    } else {
        frame_out->gpu_pdh_state = ZRQ_GPU_STATE_UNAVAILABLE;
    }

    // NVML NVIDIA Board Telemetry (board util, VRAM, temp; power/throttle only in UI mode;
    // per-process NVML queries ONLY as fallback if WDDM GPU Process Memory isn't active!)
    NvmlProcInfoV2 nvml_procs[128];
    unsigned int nvml_pcnt = 0;
    ensure_nvml();
    if (g_nvml_dev) {
        out->gpu_ok = 1;
        if (p_nvmlMem) {
            NvmlMemory m = {0, 0, 0};
            if (p_nvmlMem(g_nvml_dev, &m) == 0) {
                out->gpu_vram_used_mb = m.used / (1024ULL * 1024ULL);
                out->gpu_vram_total_mb = m.total / (1024ULL * 1024ULL);
            }
        }
        if (p_nvmlTemp) { unsigned int tc = 0; if (p_nvmlTemp(g_nvml_dev, 0, &tc) == 0) out->gpu_temp_c = tc; }
        if (p_nvmlUtil) { NvmlUtil u = {0, 0}; if (p_nvmlUtil(g_nvml_dev, &u) == 0) out->gpu_util_pct = u.gpu; }
        if (flags & ZRQ_CAP_GPU_PROCS) {
            if (p_nvmlPow)   { unsigned int mw = 0; if (p_nvmlPow(g_nvml_dev, &mw) == 0) out->gpu_power_mw = mw; }
            if (p_nvmlThrot) { unsigned long long mask = 0; if (p_nvmlThrot(g_nvml_dev, &mask) == 0) out->gpu_throttle_mask = mask; }
            if (!has_gpu_pid_map) {
                if (p_nvmlGfxProcs) {
                    unsigned int n = 64;
                    if (p_nvmlGfxProcs(g_nvml_dev, &n, nvml_procs) == 0) nvml_pcnt = n > 64 ? 64 : n;
                }
                if (p_nvmlCompProcs && nvml_pcnt < 120) {
                    unsigned int n = 128 - nvml_pcnt;
                    if (p_nvmlCompProcs(g_nvml_dev, &n, nvml_procs + nvml_pcnt) == 0) nvml_pcnt += (n > 128 - nvml_pcnt ? 128 - nvml_pcnt : n);
                }
            }
        }
    }

    // Bounded metadata-only ETW Physical Disk + Per-Process Network Telemetry
    // (ONLY active when ZRQ_CAP_ETW_IONET is requested by visible UI or `top`; NEVER runs hidden!)
    int has_etw_snap = 0;
    uint64_t etw_win_ms = 1000;
    int16_t etw_hash[2048];
    uint8_t etw_matched[ZRQ_ETW_MAX_PIDS];
    if ((flags & ZRQ_CAP_ETW_IONET) && g_etw_user_enabled) {
        if (!g_etw_atexit_reg) { g_etw_atexit_reg = 1; atexit(zrq_probe_release_ui_queries); }
        uint32_t st = zrq_etw_get_state();
        static ULONGLONG retry_at;
        if (st == ZRQ_ETW_OFF || (st==ZRQ_ETW_ERROR&&GetTickCount64()>=retry_at)) {
            retry_at=GetTickCount64()+30000;
            zrq_etw_start();
            st = zrq_etw_get_state();
        }
        frame_out->etw_state = st;
        frame_out->etw_last_err = zrq_etw_get_last_error();
        if ((st == ZRQ_ETW_ACTIVE || st == ZRQ_ETW_HELPER) && procs_out && max_procs > 0) {
            if (!g_etw_snap) g_etw_snap = (ZrqEtwSnapshot*)malloc(sizeof(ZrqEtwSnapshot));
            if (g_etw_snap && zrq_etw_harvest(g_etw_snap) == 0) {
                has_etw_snap = 1;
                frame_out->etw_providers=g_etw_snap->providers;
                frame_out->etw_state = g_etw_snap->state;
                frame_out->etw_last_err = g_etw_snap->last_win_err;
                etw_win_ms = g_etw_snap->window_ms >= 50 ? g_etw_snap->window_ms : (dt_ms >= 50 ? dt_ms : 1000);
                frame_out->etw_events_ps = (g_etw_snap->events_total * 1000ULL) / etw_win_ms;
                frame_out->etw_events_lost = g_etw_snap->events_lost;
                frame_out->etw_buffers_lost = g_etw_snap->buffers_lost;
                frame_out->etw_table_drops = g_etw_snap->table_drops;
                frame_out->etw_disk_r_bps = (g_etw_snap->total_disk_r_bytes * 1000ULL) / etw_win_ms;
                frame_out->etw_disk_w_bps = (g_etw_snap->total_disk_w_bytes * 1000ULL) / etw_win_ms;
                frame_out->etw_disk_paging_bps = (g_etw_snap->total_disk_paging_bytes * 1000ULL) / etw_win_ms;
                frame_out->etw_disk_unk_bps = ((g_etw_snap->unknown_disk_r_bytes + g_etw_snap->unknown_disk_w_bytes) * 1000ULL) / etw_win_ms;
                frame_out->etw_net_ext_tx_bps = (g_etw_snap->total_net_ext_tx_bytes * 1000ULL) / etw_win_ms;
                frame_out->etw_net_ext_rx_bps = (g_etw_snap->total_net_ext_rx_bytes * 1000ULL) / etw_win_ms;
                frame_out->etw_net_lo_bps = (g_etw_snap->total_net_lo_bytes * 1000ULL) / etw_win_ms;
                frame_out->etw_net_unk_bps = ((g_etw_snap->unknown_net_tx_bytes + g_etw_snap->unknown_net_rx_bytes) * 1000ULL) / etw_win_ms;

                memset(etw_hash, 0xFF, sizeof(etw_hash));
                if (g_etw_snap->pid_count > 0) memset(etw_matched, 0, g_etw_snap->pid_count);
                for (uint32_t ei = 0; ei < g_etw_snap->pid_count; ++ei) {
                    size_t idx = (size_t)(((uint64_t)g_etw_snap->pids[ei].pid * 2654435761ULL) & 2047u);
                    for (int p = 0; p < 32; ++p) {
                        size_t pos = (idx + (size_t)p) & 2047u;
                        if (etw_hash[pos] < 0) { etw_hash[pos] = (int16_t)ei; break; }
                    }
                }
            }
        }
    } else {
        frame_out->etw_state = zrq_etw_get_state();
        frame_out->etw_last_err = zrq_etw_get_last_error();
    }

    // Visible desktop top-level window discovery (ONLY when visible UI requests ZRQ_CAP_WINDOWS!)
    int has_win_map = 0;
    if (flags & ZRQ_CAP_WINDOWS) {
        memset(g_win_map, 0, sizeof(g_win_map));
        EnumWindows(enum_visible_win_cb, 0);
        has_win_map = 1;
    }

    // Per-PID active TCPv4 socket count in O(N+M) using reusable buffer (ONLY when ZRQ_CAP_TCP set!)
    TcpPidSlot tcp_map[TCP_MAP_MASK + 1];
    int has_tcp_map = 0;
    if ((flags & ZRQ_CAP_TCP) && procs_out && max_procs > 0) {
        DWORD tcp_sz = g_tcp_cap;
        if (!g_tcp_buf) {
            g_tcp_cap = 65536;
            g_tcp_buf = (uint8_t*)malloc(g_tcp_cap);
            tcp_sz = g_tcp_cap;
        }
        DWORD trc = g_tcp_buf ? GetExtendedTcpTable(g_tcp_buf, &tcp_sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) : ERROR_OUTOFMEMORY;
        if (trc == ERROR_INSUFFICIENT_BUFFER && tcp_sz < 4 * 1024 * 1024) {
            uint8_t* nb = (uint8_t*)realloc(g_tcp_buf, tcp_sz + 4096);
            if (nb) {
                g_tcp_buf = nb; g_tcp_cap = tcp_sz + 4096; tcp_sz = g_tcp_cap;
                trc = GetExtendedTcpTable(g_tcp_buf, &tcp_sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
            }
        }
        if (trc == NO_ERROR && g_tcp_buf) {
            memset(tcp_map, 0, sizeof(tcp_map));
            MIB_TCPTABLE_OWNER_PID* tcp_tbl = (MIB_TCPTABLE_OWNER_PID*)g_tcp_buf;
            for (DWORD ti = 0; ti < tcp_tbl->dwNumEntries; ++ti) {
                tcp_map_inc(tcp_map, tcp_tbl->table[ti].dwOwningPid);
            }
            has_tcp_map = 1;
        }
    }

    int spi_ok = query_spi_buffer();
    snprintf(g_top_handle_name, sizeof(g_top_handle_name), "none");
    snprintf(g_top_commit_name, sizeof(g_top_commit_name), "none");
    uint32_t cores=GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if(!cores) cores=frame_out->core_count;
    uint64_t cpu_denom = dt_ms > 0 ? (dt_ms * 10000ULL * (uint64_t)cores) : 0;
    g_proc_gen++;

    uint32_t pcnt = 0;
    if (spi_ok && g_spi_buf) {
        const uint8_t* cur = g_spi_buf;
        while (1) {
            const ZRQ_SPI* spi = (const ZRQ_SPI*)cur;
            uint32_t pid = (uint32_t)(uintptr_t)spi->UniqueProcessId;
            uint32_t ppid = (uint32_t)(uintptr_t)spi->InheritedFromUniqueProcessId;
            char pname[64] = "System Idle";
            if (pid == 4) snprintf(pname, sizeof(pname), "System");
            else if (spi->ImageName.Buffer && spi->ImageName.Length > 0) {
                int nl = WideCharToMultiByte(CP_UTF8, 0, spi->ImageName.Buffer, (int)(spi->ImageName.Length / sizeof(WCHAR)), pname, sizeof(pname) - 1, NULL, NULL);
                if (nl > 0) pname[nl] = '\0';
            }

            uint64_t priv_b = (uint64_t)spi->PrivatePageCount;
            uint64_t ws_b = (uint64_t)spi->WorkingSetSize;
            uint64_t priv_ws_b = (spi->WorkingSetPrivateSize.QuadPart > 0) ? (uint64_t)spi->WorkingSetPrivateSize.QuadPart : 0;
            uint64_t priv_mb = priv_b / (1024ULL * 1024ULL);
            uint64_t io_r = (uint64_t)spi->ReadTransferCount.QuadPart;
            uint64_t io_w = (uint64_t)spi->WriteTransferCount.QuadPart;
            uint64_t cpu_t = (uint64_t)spi->KernelTime.QuadPart + (uint64_t)spi->UserTime.QuadPart;

            if (pid > 4) {
                if ((uint64_t)spi->HandleCount > out->top_handle_count) {
                    out->top_handle_count = spi->HandleCount;
                    out->top_handle_pid = pid;
                    snprintf(g_top_handle_name, sizeof(g_top_handle_name), "%s", pname);
                }
                if (priv_mb > out->top_commit_mb) {
                    out->top_commit_mb = priv_mb;
                    out->top_commit_pid = pid;
                    snprintf(g_top_commit_name, sizeof(g_top_commit_name), "%s", pname);
                }
                if (_stricmp(pname, "SearchIndexer.exe") == 0) {
                    out->search_read_kb += io_r / 1024ULL;
                    out->search_write_kb += io_w / 1024ULL;
                }
            }

            if (procs_out && pcnt < max_procs) {
                ZrqProcInfo* pi_row = &procs_out[pcnt++];
                memset(pi_row, 0, sizeof(*pi_row));
                pi_row->pid = pid;
                pi_row->ppid = ppid;
                pi_row->threads = spi->NumberOfThreads;
                pi_row->handles = spi->HandleCount;
                pi_row->priv_ws_bytes = priv_ws_b;
                pi_row->priv_bytes = priv_b;
                pi_row->ws_bytes = ws_b;
                pi_row->create_time = (uint64_t)spi->CreateTime.QuadPart;
                pi_row->gpu_adapter_idx = 255;
                snprintf(pi_row->name, sizeof(pi_row->name), "%s", pname);

                ProcPrevSlot* prev = proc_cache_get(pid, pi_row->create_time, pname, flags);
                if (prev) {
                    if (prev->gen > 0 && dt_ms > 0) {
                        if (cpu_denom > 0 && cpu_t >= prev->cpu_100ns && pid != 0) {
                            uint64_t pm = ((cpu_t - prev->cpu_100ns) * 1000ULL) / cpu_denom;
                            pi_row->cpu_permille = pm > 1000 ? 1000 : (uint32_t)pm;
                        }
                        if (io_r >= prev->io_read) pi_row->io_read_kbs = ((io_r - prev->io_read) * 1000ULL) / (dt_ms * 1024ULL);
                        if (io_w >= prev->io_write) pi_row->io_write_kbs = ((io_w - prev->io_write) * 1000ULL) / (dt_ms * 1024ULL);
                        if (spi->PageFaultCount >= prev->page_faults) pi_row->page_faults_ps = ((uint64_t)(spi->PageFaultCount - prev->page_faults) * 1000ULL) / dt_ms;
                    }
                    prev->cpu_100ns = cpu_t;
                    prev->io_read = io_r;
                    prev->io_write = io_w;
                    prev->page_faults = spi->PageFaultCount;
                    prev->gen = g_proc_gen;
                    pi_row->proc_flags = prev->cached_flags;
                    snprintf(pi_row->exe_path, sizeof(pi_row->exe_path), "%s", prev->exe_path);
                    snprintf(pi_row->app_name, sizeof(pi_row->app_name), "%s", prev->app_name[0] ? prev->app_name : pname);
                } else {
                    resolve_friendly_app_name(pname, "", pi_row->app_name, sizeof(pi_row->app_name));
                }

                if (has_win_map) {
                    const char* wt = find_win_title_for_pid(pid);
                    if (wt && wt[0]) {
                        pi_row->proc_flags |= ZRQ_PFLAG_HAS_WINDOW;
                        snprintf(pi_row->win_title, sizeof(pi_row->win_title), "%s", wt);
                    }
                }

                // WDDM per-PID GPU utilization (%) + Dedicated/Shared GPU Memory
                if (has_gpu_pid_map) {
                    const GpuPidAgg* gpa = gpu_pid_find(gpu_pid_map, pid);
                    if (gpa) {
                        pi_row->gpu_util_permille = gpa->util_pm;
                        pi_row->gpu_adapter_idx = gpa->adapter_idx;
                        snprintf(pi_row->gpu_eng_name, sizeof(pi_row->gpu_eng_name), "%s", gpa->eng_name);
                        pi_row->gpu_vram_bytes = gpa->ded_bytes;
                        pi_row->gpu_shared_bytes = gpa->shr_bytes;
                    }
                }
                // NVML VRAM fallback ONLY if WDDM GPU Process Memory wasn't populated for this PID
                if (pi_row->gpu_vram_bytes == 0 && nvml_pcnt > 0) {
                    for (unsigned int g = 0; g < nvml_pcnt; ++g) {
                        if (nvml_procs[g].pid == pid && nvml_procs[g].usedGpuMemory != ~0ULL) {
                            pi_row->gpu_vram_bytes += nvml_procs[g].usedGpuMemory;
                        }
                    }
                }
                if (has_tcp_map) {
                    pi_row->tcp_conns = tcp_map_get(tcp_map, pid);
                }
                if (has_etw_snap && g_etw_snap) {
                    size_t eidx = (size_t)(((uint64_t)pid * 2654435761ULL) & 2047u);
                    for (int ep = 0; ep < 32; ++ep) {
                        int16_t slot = etw_hash[(eidx + (size_t)ep) & 2047u];
                        if (slot < 0) break;
                        const ZrqEtwPidDelta* ed = &g_etw_snap->pids[slot];
                        if (ed->pid == pid) {
                            etw_matched[slot] = 1;
                            pi_row->disk_r_bps = (ed->disk_r_bytes * 1000ULL) / etw_win_ms;
                            pi_row->disk_w_bps = (ed->disk_w_bytes * 1000ULL) / etw_win_ms;
                            pi_row->disk_paging_bps = (ed->disk_paging_bytes * 1000ULL) / etw_win_ms;
                            pi_row->disk_io_cnt = ed->disk_cnt > 4 ? 4 : ed->disk_cnt;
                            for (uint8_t di = 0; di < pi_row->disk_io_cnt; ++di) {
                                pi_row->disk_io[di].disk_num = ed->disks[di].disk_num;
                                pi_row->disk_io[di].read_bps = (ed->disks[di].read_bytes * 1000ULL) / etw_win_ms;
                                pi_row->disk_io[di].write_bps = (ed->disks[di].write_bytes * 1000ULL) / etw_win_ms;
                            }
                            pi_row->net_tx_bps = (ed->net_tx_bytes * 1000ULL) / etw_win_ms;
                            pi_row->net_rx_bps = (ed->net_rx_bytes * 1000ULL) / etw_win_ms;
                            pi_row->net_lo_bps = ((ed->net_lo_tx_bytes + ed->net_lo_rx_bytes) * 1000ULL) / etw_win_ms;
                            pi_row->net_tcp_bps = (ed->net_tcp_bytes * 1000ULL) / etw_win_ms;
                            pi_row->net_udp_bps = (ed->net_udp_bytes * 1000ULL) / etw_win_ms;
                            break;
                        }
                    }
                }
            }

            if (spi->NextEntryOffset == 0) break;
            cur += spi->NextEntryOffset;
        }
    }
    // Reconcile any PIDs that generated ETW Disk/Net events and exited before SystemProcessInformation!
    if (has_etw_snap && g_etw_snap) {
        uint64_t ex_disk = 0, ex_net = 0;
        for (uint32_t ei = 0; ei < g_etw_snap->pid_count; ++ei) {
            if (!etw_matched[ei]) {
                const ZrqEtwPidDelta* ed = &g_etw_snap->pids[ei];
                ex_disk += ed->disk_r_bytes + ed->disk_w_bytes;
                ex_net += ed->net_tx_bytes + ed->net_rx_bytes;
            }
        }
        frame_out->etw_disk_exited_bps = (ex_disk * 1000ULL) / etw_win_ms;
        frame_out->etw_net_exited_bps = (ex_net * 1000ULL) / etw_win_ms;
    }
    frame_out->proc_count_actual = pcnt;
    QueryPerformanceCounter(&qt1);
    frame_out->collector_us = (uint32_t)(((qt1.QuadPart - qt0.QuadPart) * 1000000LL) / qf.QuadPart);
    return 0;
}

int32_t zrq_probe_capture_full(ZrqFullFrame* frame_out, ZrqProcInfo* procs_out, uint32_t max_procs) {
    return zrq_probe_capture_full_ex(frame_out, procs_out, max_procs, ZRQ_CAP_ALL);
}

int32_t zrq_probe_system(ZrqRawSample* out) {
    if (!out) return -1;
    ZrqFullFrame f;
    int32_t rc = zrq_probe_capture_full_ex(&f, NULL, 0, 0);
    if (rc == 0) *out = f.sys;
    return rc;
}

uint64_t zrq_probe_top_handle_name(uint8_t* dst, size_t cap) {
    if (!dst || cap == 0) return 0;
    size_t n = strlen(g_top_handle_name); if (n > cap) n = cap;
    memcpy(dst, g_top_handle_name, n); return (uint64_t)n;
}

uint64_t zrq_probe_top_commit_name(uint8_t* dst, size_t cap) {
    if (!dst || cap == 0) return 0;
    size_t n = strlen(g_top_commit_name); if (n > cap) n = cap;
    memcpy(dst, g_top_commit_name, n); return (uint64_t)n;
}

void zrq_probe_sleep_ms(uint32_t ms) { Sleep(ms); }

// ============================================================================
// Safe User-Initiated Process Actions (Strict PID + CreateTime Verification!)
// Non-elevated only: NEVER elevates, NEVER impersonates, NEVER targets PID<=4 or self!
// ============================================================================

static uint64_t handle_create_time(HANDLE hp) {
    FILETIME ct, et, kt, ut;
    if (!GetProcessTimes(hp, &ct, &et, &kt, &ut)) return 0;
    return ((uint64_t)ct.dwHighDateTime << 32) | ct.dwLowDateTime;
}

int32_t zrq_proc_verify_identity(uint32_t pid, uint64_t expected_create_time) {
    if (pid <= 4 || pid == GetCurrentProcessId()) return ZRQ_ACT_PROTECTED;
    if (expected_create_time == 0) return ZRQ_ACT_STALE_IDENTITY;
    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) {
        DWORD err = GetLastError();
        return (err == ERROR_ACCESS_DENIED) ? ZRQ_ACT_ACCESS_DENIED : ZRQ_ACT_EXITED;
    }
    uint64_t actual = handle_create_time(hp);
    CloseHandle(hp);
    if (actual == 0) return ZRQ_ACT_EXITED;
    return (actual == expected_create_time) ? ZRQ_ACT_OK : ZRQ_ACT_STALE_IDENTITY;
}

typedef struct {
    uint32_t target_pid;
    int      sent_count;
} CloseWinCtx;

static BOOL CALLBACK post_wm_close_cb(HWND hwnd, LPARAM lp) {
    CloseWinCtx* ctx = (CloseWinCtx*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == ctx->target_pid && IsWindowVisible(hwnd) && GetWindow(hwnd, GW_OWNER) == NULL) {
        if (PostMessageW(hwnd, WM_CLOSE, 0, 0)) ctx->sent_count++;
    }
    return TRUE;
}

int32_t zrq_proc_graceful_close(uint32_t pid, uint64_t expected_create_time) {
    int32_t id = zrq_proc_verify_identity(pid, expected_create_time);
    if (id != ZRQ_ACT_OK) return id;
    CloseWinCtx ctx = { pid, 0 };
    EnumWindows(post_wm_close_cb, (LPARAM)&ctx);
    return ctx.sent_count > 0 ? ZRQ_ACT_OK : ZRQ_ACT_NO_WINDOW;
}

int32_t zrq_proc_terminate(uint32_t pid, uint64_t expected_create_time, uint32_t* win32_err_out) {
    if (win32_err_out) *win32_err_out = 0;
    if (pid <= 4 || pid == GetCurrentProcessId()) return ZRQ_ACT_PROTECTED;
    if (expected_create_time == 0) return ZRQ_ACT_STALE_IDENTITY;

    // Open BOTH TERMINATE + QUERY_LIMITED on ONE handle -> verify CreateTime ON THIS EXACT HANDLE (zero TOCTOU!)
    HANDLE hp = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) {
        DWORD err = GetLastError();
        if (win32_err_out) *win32_err_out = err;
        return (err == ERROR_ACCESS_DENIED) ? ZRQ_ACT_ACCESS_DENIED : ZRQ_ACT_EXITED;
    }
    uint64_t actual = handle_create_time(hp);
    if (actual == 0 || actual != expected_create_time) {
        CloseHandle(hp);
        return (actual == 0) ? ZRQ_ACT_EXITED : ZRQ_ACT_STALE_IDENTITY;
    }
    BOOL ok = TerminateProcess(hp, 1);
    DWORD err = ok ? 0 : GetLastError();
    CloseHandle(hp);
    if (win32_err_out) *win32_err_out = err;
    if (ok) return ZRQ_ACT_OK;
    return (err == ERROR_ACCESS_DENIED) ? ZRQ_ACT_ACCESS_DENIED : ZRQ_ACT_ERROR;
}

int32_t zrq_proc_terminate_tree(uint32_t root_pid, uint64_t expected_create_time, uint32_t* killed_out, uint32_t* denied_out) {
    if (killed_out) *killed_out = 0;
    if (denied_out) *denied_out = 0;
    int32_t id = zrq_proc_verify_identity(root_pid, expected_create_time);
    if (id != ZRQ_ACT_OK) return id;

    // Snapshot all live (pid, ppid, create_time) to identify genuine descendants (child.create_time >= parent.create_time!)
    typedef struct { uint32_t pid; uint32_t ppid; uint64_t ctime; uint8_t in_tree; } TreeNode;
    TreeNode nodes[ZRQ_MAX_PROCS];
    uint32_t n = 0;
    if (query_spi_buffer() && g_spi_buf) {
        const uint8_t* cur = g_spi_buf;
        while (n < ZRQ_MAX_PROCS) {
            const ZRQ_SPI* spi = (const ZRQ_SPI*)cur;
            nodes[n].pid = (uint32_t)(uintptr_t)spi->UniqueProcessId;
            nodes[n].ppid = (uint32_t)(uintptr_t)spi->InheritedFromUniqueProcessId;
            nodes[n].ctime = (uint64_t)spi->CreateTime.QuadPart;
            nodes[n].in_tree = (nodes[n].pid == root_pid && nodes[n].ctime == expected_create_time) ? 1 : 0;
            n++;
            if (spi->NextEntryOffset == 0) break;
            cur += spi->NextEntryOffset;
        }
    }
    // Fixed-point descendant expansion (rejecting recycled PIDs where child.ctime < parent.ctime!)
    uint32_t my_pid = GetCurrentProcessId();
    for (int pass = 0; pass < 16; ++pass) {
        int added = 0;
        for (uint32_t i = 0; i < n; ++i) {
            if (nodes[i].in_tree || nodes[i].pid <= 4 || nodes[i].pid == my_pid) continue;
            for (uint32_t j = 0; j < n; ++j) {
                if (nodes[j].in_tree && nodes[j].pid == nodes[i].ppid && nodes[i].ctime >= nodes[j].ctime) {
                    nodes[i].in_tree = 1;
                    added = 1;
                    break;
                }
            }
        }
        if (!added) break;
    }

    // Terminate children first (newest create_time first), then root last
    uint32_t killed = 0, denied = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (!nodes[i].in_tree || nodes[i].pid == root_pid) continue;
        uint32_t werr = 0;
        int32_t rc = zrq_proc_terminate(nodes[i].pid, nodes[i].ctime, &werr);
        if (rc == ZRQ_ACT_OK) killed++;
        else if (rc == ZRQ_ACT_ACCESS_DENIED || rc == ZRQ_ACT_PROTECTED) denied++;
    }
    uint32_t root_err = 0;
    int32_t root_rc = zrq_proc_terminate(root_pid, expected_create_time, &root_err);
    if (root_rc == ZRQ_ACT_OK) killed++;
    else if (root_rc == ZRQ_ACT_ACCESS_DENIED || root_rc == ZRQ_ACT_PROTECTED) denied++;
    if (killed_out) *killed_out = killed;
    if (denied_out) *denied_out = denied;
    return (killed > 0 && denied == 0) ? ZRQ_ACT_OK : (root_rc != ZRQ_ACT_OK ? root_rc : ZRQ_ACT_ACCESS_DENIED);
}

// ============================================================================
// JSON Exporters (Full Process+Perf+Multi-GPU Snapshot, Services, Startup, Storage)
// ============================================================================

static size_t jesc(const char* s, char* out, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; s[i] && j + 6 < cap; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { out[j++] = '\\'; out[j++] = (char)c; }
        else if (c < 32) { out[j++] = ' '; }
        else out[j++] = (char)c;
    }
    out[j] = '\0';
    return j;
}

static ZrqProcInfo* g_json_scratch = NULL;

uint64_t zrq_probe_format_frame_json(const ZrqFullFrame* f, const ZrqProcInfo* procs_in, uint32_t n, uint8_t* dst, size_t cap, uint32_t max_procs) {
    if (!f || !dst || cap < 256) return 0;
    if (n > ZRQ_MAX_PROCS) n = ZRQ_MAX_PROCS;

    uint32_t order[ZRQ_MAX_PROCS];
    for (uint32_t i = 0; i < n; ++i) order[i] = i;
    uint32_t emit_n = (max_procs > 0 && max_procs < n) ? max_procs : n;
    if (procs_in && n > 1) {
        for (uint32_t i = 0; i < emit_n; ++i) {
            uint32_t best = i;
            const ZrqProcInfo* pb = &procs_in[order[best]];
            for (uint32_t j = i + 1; j < n; ++j) {
                const ZrqProcInfo* pj = &procs_in[order[j]];
                if (pj->cpu_permille > pb->cpu_permille ||
                    (pj->cpu_permille == pb->cpu_permille && pj->priv_ws_bytes > pb->priv_ws_bytes)) {
                    best = j;
                    pb = pj;
                }
            }
            if (best != i) { uint32_t t = order[i]; order[i] = order[best]; order[best] = t; }
        }
    }

    char* o = (char*)dst;
    size_t pos = 0;
    char e_busy[64]; jesc(f->busy_disk, e_busy, sizeof(e_busy));
    pos += (size_t)snprintf(o + pos, cap - pos,
        "{\"ts_ms\":%llu,\"tick_gap_ms\":%llu,\"uptime_sec\":%llu,\"collector_us\":%u,\"cpu_permille\":%u,\"core_count\":%u,\"cores\":[",
        (unsigned long long)f->ts_ms, (unsigned long long)f->tick_gap_ms, (unsigned long long)f->sys.uptime_sec,
        f->collector_us, f->cpu_total_permille, f->core_count);
    for (uint32_t c = 0; c < f->core_count && pos + 16 < cap; ++c) {
        pos += (size_t)snprintf(o + pos, cap - pos, "%s%u", c ? "," : "", f->core_permille[c]);
    }
    pos += (size_t)snprintf(o + pos, cap - pos,
        "],\"ram_total_mb\":%llu,\"ram_avail_mb\":%llu,\"commit_used_mb\":%llu,\"commit_limit_mb\":%llu,\"nonpaged_mb\":%llu,\"paged_mb\":%llu,\"hard_faults_ps\":%llu,\"disk_active_pm\":%u,\"disk_total_kbs\":%llu,\"net_rx_kbs\":%llu,\"net_tx_kbs\":%llu,\"net_util_pm\":%u,\"tcp_estab\":%llu,\"tcp_retrans\":%llu,\"tcp_retrans_ps_x10\":%u,\"etw_state\":%u,\"etw_providers\":%u,\"etw_ev_ps\":%llu,\"etw_lost\":%llu,\"etw_disk_r_bps\":%llu,\"etw_disk_w_bps\":%llu,\"etw_disk_pg_bps\":%llu,\"etw_disk_unk_bps\":%llu,\"etw_disk_exited_bps\":%llu,\"etw_net_tx_bps\":%llu,\"etw_net_rx_bps\":%llu,\"etw_net_lo_bps\":%llu,\"etw_net_unk_bps\":%llu,\"etw_net_exited_bps\":%llu,\"gpu_ok\":%s,\"gpu_util_pct\":%llu,\"gpu_pdh_state\":%u,\"gpu_wddm_pm\":%u,\"gpu_vram_used_mb\":%llu,\"gpu_vram_total_mb\":%llu,\"gpu_temp_c\":%llu,\"gpu_power_w\":%llu,\"pagefile_on_c\":%s,\"pagefile_on_d\":%s,\"max_disk_ms_x10\":%u,\"max_disk_queue_x10\":%u,\"busy_disk\":\"%s\",\"gpus\":[",
        (unsigned long long)f->sys.ram_total_mb, (unsigned long long)f->sys.ram_avail_mb,
        (unsigned long long)f->sys.commit_used_mb, (unsigned long long)f->sys.commit_limit_mb,
        (unsigned long long)f->sys.nonpaged_pool_mb, (unsigned long long)f->sys.paged_pool_mb,
        (unsigned long long)f->hard_faults_ps, f->disk_active_permille, (unsigned long long)f->disk_total_kbs,
        (unsigned long long)f->net_rx_kbs, (unsigned long long)f->net_tx_kbs, f->net_util_permille,
        (unsigned long long)f->sys.tcp_curr_estab, (unsigned long long)f->sys.tcp_retrans_segs, f->tcp_retrans_ps_x10,
        f->etw_state, f->etw_providers, (unsigned long long)f->etw_events_ps, (unsigned long long)f->etw_events_lost,
        (unsigned long long)f->etw_disk_r_bps, (unsigned long long)f->etw_disk_w_bps, (unsigned long long)f->etw_disk_paging_bps,
        (unsigned long long)f->etw_disk_unk_bps, (unsigned long long)f->etw_disk_exited_bps,
        (unsigned long long)f->etw_net_ext_tx_bps, (unsigned long long)f->etw_net_ext_rx_bps, (unsigned long long)f->etw_net_lo_bps,
        (unsigned long long)f->etw_net_unk_bps, (unsigned long long)f->etw_net_exited_bps,
        f->sys.gpu_ok ? "true" : "false", (unsigned long long)f->sys.gpu_util_pct,
        f->gpu_pdh_state, f->gpu_wddm_permille,
        (unsigned long long)f->sys.gpu_vram_used_mb, (unsigned long long)f->sys.gpu_vram_total_mb,
        (unsigned long long)f->sys.gpu_temp_c, (unsigned long long)(f->sys.gpu_power_mw / 1000ULL),
        f->sys.pagefile_on_c ? "true" : "false", f->sys.pagefile_on_d ? "true" : "false",
        f->max_disk_ms_x10, f->max_disk_queue_x10, e_busy);

    for (uint32_t g = 0; g < f->gpu_adapter_count && pos + 240 < cap; ++g) {
        const ZrqGpuAdapterInfo* ga = &f->gpus[g];
        char gn[192], ge[48]; jesc(ga->name, gn, sizeof(gn)); jesc(ga->dominant_eng, ge, sizeof(ge));
        pos += (size_t)snprintf(o + pos, cap - pos,
            "%s{\"name\":\"%s\",\"software\":%s,\"util_pm\":%u,\"eng_3d_pm\":%u,\"eng_copy_pm\":%u,\"eng_viddec_pm\":%u,\"eng_videnc_pm\":%u,\"eng_compute_pm\":%u,\"dominant_eng\":\"%s\",\"ded_used_mb\":%llu,\"ded_total_mb\":%llu,\"shr_used_mb\":%llu}",
            g ? "," : "", gn, ga->is_software ? "true" : "false", ga->util_permille,
            ga->eng_3d_pm, ga->eng_copy_pm, ga->eng_viddec_pm, ga->eng_videnc_pm, ga->eng_compute_pm, ge,
            (unsigned long long)ga->dedicated_used_mb, (unsigned long long)ga->dedicated_total_mb, (unsigned long long)ga->shared_used_mb);
    }
    pos += (size_t)snprintf(o + pos, cap - pos, "],\"disks\":[");
    for (uint32_t d = 0; d < f->disk_count && pos + 128 < cap; ++d) {
        char ed[64]; jesc(f->disks[d].label, ed, sizeof(ed));
        pos += (size_t)snprintf(o + pos, cap - pos,
            "%s{\"label\":\"%s\",\"read_kbs\":%llu,\"write_kbs\":%llu,\"avg_ms_x10\":%u,\"queue_x10\":%u}",
            d ? "," : "", ed, (unsigned long long)f->disks[d].read_kbs, (unsigned long long)f->disks[d].write_kbs,
            f->disks[d].avg_ms_x10, f->disks[d].queue_x10);
    }
    pos += (size_t)snprintf(o + pos, cap - pos, "],\"proc_total\":%u,\"procs\":[", n);

    if (procs_in) {
        for (uint32_t i = 0; i < emit_n && pos + 760 < cap; ++i) {
            const ZrqProcInfo* p = &procs_in[order[i]];
            char en[128], ea[160], ep[520], eg[40];
            jesc(p->name, en, sizeof(en));
            jesc(p->app_name, ea, sizeof(ea));
            jesc(p->exe_path, ep, sizeof(ep));
            jesc(p->gpu_eng_name, eg, sizeof(eg));
            pos += (size_t)snprintf(o + pos, cap - pos,
                "%s{\"pid\":%u,\"ppid\":%u,\"created\":%llu,\"name\":\"%s\",\"app\":\"%s\",\"cpu_pm\":%u,\"priv_ws_kb\":%llu,\"priv_kb\":%llu,\"ws_kb\":%llu,\"threads\":%u,\"handles\":%u,\"io_r_kbs\":%llu,\"io_w_kbs\":%llu,\"disk_r_bps\":%llu,\"disk_w_bps\":%llu,\"disk_pg_bps\":%llu,\"net_tx_bps\":%llu,\"net_rx_bps\":%llu,\"net_lo_bps\":%llu,\"net_tcp_bps\":%llu,\"net_udp_bps\":%llu,\"faults_ps\":%llu,\"gpu_pm\":%u,\"gpu_eng\":\"%s\",\"gpu_mb\":%llu,\"gpu_shr_mb\":%llu,\"tcp\":%u,\"flags\":%u,\"exe\":\"%s\"}",
                i ? "," : "", p->pid, p->ppid, (unsigned long long)p->create_time, en, ea, p->cpu_permille,
                (unsigned long long)(p->priv_ws_bytes / 1024ULL),
                (unsigned long long)(p->priv_bytes / 1024ULL), (unsigned long long)(p->ws_bytes / 1024ULL),
                p->threads, p->handles, (unsigned long long)p->io_read_kbs, (unsigned long long)p->io_write_kbs,
                (unsigned long long)p->disk_r_bps, (unsigned long long)p->disk_w_bps, (unsigned long long)p->disk_paging_bps,
                (unsigned long long)p->net_tx_bps, (unsigned long long)p->net_rx_bps, (unsigned long long)p->net_lo_bps,
                (unsigned long long)p->net_tcp_bps, (unsigned long long)p->net_udp_bps,
                (unsigned long long)p->page_faults_ps, p->gpu_util_permille, eg,
                (unsigned long long)(p->gpu_vram_bytes / (1024ULL * 1024ULL)),
                (unsigned long long)(p->gpu_shared_bytes / (1024ULL * 1024ULL)),
                p->tcp_conns, p->proc_flags, ep);
        }
    }
    pos += (size_t)snprintf(o + pos, cap - pos, "]}");
    return (uint64_t)pos;
}

uint64_t zrq_probe_full_json(uint8_t* dst, size_t cap, uint32_t max_procs) {
    if (!dst || cap < 256) return 0;
    if (!g_json_scratch) g_json_scratch = (ZrqProcInfo*)malloc(ZRQ_MAX_PROCS * sizeof(ZrqProcInfo));
    if (!g_json_scratch) return 0;
    ZrqFullFrame f;
    zrq_probe_capture_full_ex(&f, g_json_scratch, ZRQ_MAX_PROCS, ZRQ_CAP_TCP | ZRQ_CAP_EXE | ZRQ_CAP_GPU_PROCS | ZRQ_CAP_ETW_IONET);
    return zrq_probe_format_frame_json(&f, g_json_scratch, f.proc_count_actual, dst, cap, max_procs);
}

uint64_t zrq_probe_services_json(uint8_t* dst, size_t cap) {
    if (!dst || cap < 64) return 0;
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) return (uint64_t)snprintf((char*)dst, cap, "[]");

    DWORD need = 0, cnt = 0, resume = 0;
    EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, NULL, 0, &need, &cnt, &resume, NULL);
    uint8_t* buf = (uint8_t*)malloc(need + 4096);
    if (!buf) { CloseServiceHandle(scm); return (uint64_t)snprintf((char*)dst, cap, "[]"); }

    char* o = (char*)dst;
    size_t pos = 0;
    o[pos++] = '[';
    if (EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, buf, need + 4096, &need, &cnt, &resume, NULL)) {
        ENUM_SERVICE_STATUS_PROCESSW* arr = (ENUM_SERVICE_STATUS_PROCESSW*)buf;
        for (DWORD i = 0; i < cnt && pos + 320 < cap; ++i) {
            char sn[128] = "", dn[192] = "", esn[256], edn[384];
            WideCharToMultiByte(CP_UTF8, 0, arr[i].lpServiceName, -1, sn, sizeof(sn) - 1, NULL, NULL);
            WideCharToMultiByte(CP_UTF8, 0, arr[i].lpDisplayName, -1, dn, sizeof(dn) - 1, NULL, NULL);
            jesc(sn, esn, sizeof(esn));
            jesc(dn, edn, sizeof(edn));
            const char* st = (arr[i].ServiceStatusProcess.dwCurrentState == SERVICE_RUNNING) ? "Running"
                : ((arr[i].ServiceStatusProcess.dwCurrentState == SERVICE_STOPPED) ? "Stopped" : "Pending");
            DWORD start_ty = 3;
            char rpath[256]; snprintf(rpath, sizeof(rpath), "SYSTEM\\CurrentControlSet\\Services\\%s", sn);
            HKEY hk = NULL;
            if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, rpath, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
                DWORD dsz = sizeof(start_ty);
                RegQueryValueExA(hk, "Start", NULL, NULL, (LPBYTE)&start_ty, &dsz);
                RegCloseKey(hk);
            }
            const char* sty = (start_ty == 2) ? "Auto" : ((start_ty == 3) ? "Manual" : ((start_ty == 4) ? "Disabled" : "System"));
            pos += (size_t)snprintf(o + pos, cap - pos,
                "%s{\"name\":\"%s\",\"display\":\"%s\",\"state\":\"%s\",\"start\":\"%s\",\"pid\":%u}",
                i ? "," : "", esn, edn, st, sty, (unsigned)arr[i].ServiceStatusProcess.dwProcessId);
        }
    }
    o[pos++] = ']'; o[pos] = '\0';
    free(buf);
    CloseServiceHandle(scm);
    return (uint64_t)pos;
}

static void append_run_key(HKEY root, const char* subkey, const char* src_lbl, char* o, size_t cap, size_t* pos, int* first) {
    HKEY hk = NULL;
    if (RegOpenKeyExA(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return;
    for (DWORD i = 0; *pos + 400 < cap; ++i) {
        char vn[160], vd[512];
        DWORD vnl = sizeof(vn) - 1, vdl = sizeof(vd) - 1, ty = 0;
        LONG rc = RegEnumValueA(hk, i, vn, &vnl, NULL, &ty, (LPBYTE)vd, &vdl);
        if (rc != ERROR_SUCCESS) break;
        if (ty != REG_SZ && ty != REG_EXPAND_SZ) continue;
        vn[vnl] = '\0'; vd[vdl] = '\0';
        char evn[320], evd[1024], esrc[64];
        jesc(vn, evn, sizeof(evn)); jesc(vd, evd, sizeof(evd)); jesc(src_lbl, esrc, sizeof(esrc));
        *pos += (size_t)snprintf(o + *pos, cap - *pos, "%s{\"name\":\"%s\",\"source\":\"%s\",\"command\":\"%s\"}",
            (*first) ? "" : ",", evn, esrc, evd);
        *first = 0;
    }
    RegCloseKey(hk);
}

uint64_t zrq_probe_startup_json(uint8_t* dst, size_t cap) {
    if (!dst || cap < 64) return 0;
    char* o = (char*)dst;
    size_t pos = 0; int first = 1;
    o[pos++] = '[';
    append_run_key(HKEY_CURRENT_USER,  "Software\\Microsoft\\Windows\\CurrentVersion\\Run", "HKCU\\Run", o, cap, &pos, &first);
    append_run_key(HKEY_LOCAL_MACHINE, "Software\\Microsoft\\Windows\\CurrentVersion\\Run", "HKLM\\Run", o, cap, &pos, &first);
    append_run_key(HKEY_LOCAL_MACHINE, "Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run", "HKLM\\Run32", o, cap, &pos, &first);
    o[pos++] = ']'; o[pos] = '\0';
    return (uint64_t)pos;
}

uint64_t zrq_probe_storage_json(uint8_t* dst, size_t cap) {
    if (!dst || cap < 64) return 0;
    ZrqFullFrame f; memset(&f, 0, sizeof(f));
    collect_pdh_metrics(&f);

    char* o = (char*)dst;
    size_t pos = 0; int first = 1;
    pos += (size_t)snprintf(o + pos, cap - pos, "{\"volumes\":[");
    DWORD mask = GetLogicalDrives();
    for (int i = 2; i < 26 && pos + 256 < cap; ++i) {
        if ((mask & (1u << i)) == 0) continue;
        char d = (char)('A' + i);
        char root[4] = { d, ':', '\\', '\0' };
        UINT dt = GetDriveTypeA(root);
        if (dt != DRIVE_FIXED && dt != DRIVE_REMOVABLE) continue;
        char lbl[64] = "", fs[24] = "", elbl[128];
        GetVolumeInformationA(root, lbl, sizeof(lbl), NULL, NULL, NULL, fs, sizeof(fs));
        ULARGE_INTEGER avail = {0}, tot = {0}, freeb = {0};
        GetDiskFreeSpaceExA(root, &avail, &tot, &freeb);
        jesc(lbl, elbl, sizeof(elbl));
        pos += (size_t)snprintf(o + pos, cap - pos,
            "%s{\"drive\":\"%c:\",\"label\":\"%s\",\"fs\":\"%s\",\"type\":\"%s\",\"total_gb_x10\":%llu,\"free_gb_x10\":%llu}",
            first ? "" : ",", d, elbl, fs, dt == DRIVE_FIXED ? "Fixed" : "Removable",
            (unsigned long long)((tot.QuadPart * 10ULL) / (1024ULL * 1024ULL * 1024ULL)),
            (unsigned long long)((freeb.QuadPart * 10ULL) / (1024ULL * 1024ULL * 1024ULL)));
        first = 0;
    }
    pos += (size_t)snprintf(o + pos, cap - pos, "],\"disks\":[");
    for (uint32_t d = 0; d < f.disk_count && pos + 160 < cap; ++d) {
        char ed[64]; jesc(f.disks[d].label, ed, sizeof(ed));
        pos += (size_t)snprintf(o + pos, cap - pos,
            "%s{\"label\":\"%s\",\"read_kbs\":%llu,\"write_kbs\":%llu,\"avg_ms_x10\":%u,\"queue_x10\":%u}",
            d ? "," : "", ed, (unsigned long long)f.disks[d].read_kbs, (unsigned long long)f.disks[d].write_kbs,
            f.disks[d].avg_ms_x10, f.disks[d].queue_x10);
    }
    pos += (size_t)snprintf(o + pos, cap - pos, "]}");
    return (uint64_t)pos;
}

// ============================================================================
// Safe Job-Object Admission Runner (ONLY for explicitly enrolled child command!)
// ============================================================================

int32_t zrq_probe_run_bounded(
    const char* cmdline, size_t cmd_len,
    uint64_t max_ram_mb, uint32_t cpu_pct, uint32_t timeout_sec,
    ZrqBoundedResult* res_out
) {
    if (!cmdline || cmd_len == 0 || !res_out) return -1;
    memset(res_out, 0, sizeof(*res_out));

    WCHAR wcmd[4096];
    int wn = MultiByteToWideChar(CP_UTF8, 0, cmdline, (int)cmd_len, wcmd, 4095);
    if (wn <= 0) return -2;
    wcmd[wn] = L'\0';

    HANDLE hJob = CreateJobObjectW(NULL, NULL);
    if (!hJob) return -3;

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
    memset(&jeli, 0, sizeof(jeli));
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (max_ram_mb > 0) {
        jeli.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        jeli.ProcessMemoryLimit = (SIZE_T)(max_ram_mb * 1024ULL * 1024ULL);
    }
    SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));

    if (cpu_pct > 0 && cpu_pct < 100) {
        JOBOBJECT_CPU_RATE_CONTROL_INFORMATION jcpu;
        memset(&jcpu, 0, sizeof(jcpu));
        jcpu.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE | JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP;
        jcpu.CpuRate = cpu_pct * 100u;
        SetInformationJobObject(hJob, JobObjectCpuRateControlInformation, &jcpu, sizeof(jcpu));
    }

    STARTUPINFOW si; memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    PROCESS_INFORMATION pi; memset(&pi, 0, sizeof(pi));
    uint64_t t0 = GetTickCount64();
    if (!CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(hJob);
        return -4;
    }
    if (!AssignProcessToJobObject(hJob, pi.hProcess)) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(hJob);
        return -5;
    }
    ResumeThread(pi.hThread);

    DWORD wait_ms = (timeout_sec > 0 && timeout_sec <= 3600) ? (timeout_sec * 1000u) : 60000u;
    DWORD wr = WaitForSingleObject(pi.hProcess, wait_ms);
    if (wr == WAIT_TIMEOUT) {
        res_out->hit_timeout = 1;
        TerminateJobObject(hJob, 124);
        WaitForSingleObject(pi.hProcess, 2000);
    }
    res_out->elapsed_ms = GetTickCount64() - t0;

    DWORD ec = 0;
    GetExitCodeProcess(pi.hProcess, &ec);
    res_out->exit_code = (int32_t)ec;

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION qeli;
    memset(&qeli, 0, sizeof(qeli));
    if (QueryInformationJobObject(hJob, JobObjectExtendedLimitInformation, &qeli, sizeof(qeli), NULL)) {
        res_out->peak_mem_bytes = (uint64_t)qeli.PeakProcessMemoryUsed;
        if (max_ram_mb > 0 && res_out->peak_mem_bytes >= max_ram_mb * 1024ULL * 1024ULL * 95ULL / 100ULL && ec != 0) {
            res_out->hit_mem_limit = 1;
        }
    }
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION jbai;
    memset(&jbai, 0, sizeof(jbai));
    if (QueryInformationJobObject(hJob, JobObjectBasicAccountingInformation, &jbai, sizeof(jbai), NULL)) {
        res_out->cpu_ms = (uint64_t)((jbai.TotalUserTime.QuadPart + jbai.TotalKernelTime.QuadPart) / 10000ULL);
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(hJob);
    return 0;
}
