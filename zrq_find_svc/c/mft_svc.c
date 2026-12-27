#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <winioctl.h>
#include <sddl.h>
#include <psapi.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "zrq_proto.h"
#include "zrqs2_engine.h"
#include "exclusions.h"

#define SVC_VERSION_STR          "2.0.1"
#define ZRQ_SVC_FLAG_STANDALONE  1u
#define ZRQ_MAX_PIPE_INSTANCES   8u
#define ZRQ_WORKER_POOL_SIZE     6u
#define ZRQ_CLIENT_QUEUE_CAP     8u
#define ZRQ_DEFAULT_READ_MS      2000u
#define ZRQ_DEFAULT_WRITE_MS     5000u

typedef struct {
    uint64_t start_tick;
    uint64_t scan_ms;
    volatile LONG ready;
    volatile LONG vol_count;
    volatile LONG active_workers;
    volatile LONG64 rejected_clients;
    volatile LONG64 timed_out_clients;
    volatile LONG64 auth_rejected;
    int elevated_mode;
    int standalone_unpriv;
    DWORD read_timeout_ms;
    DWORD write_timeout_ms;
    int auto_drives;
    int watch_dir_mode;
    Zrqs2Volume vols[ZRQS2_MAX_VOLUMES];
    char fs_names[ZRQS2_MAX_VOLUMES][16];
    char user_sid[128];
    char owner_sid[128];
    char pipe_name[128];
    char cache_dir[512];
    char watch_dir[512];
    SRWLOCK vol_list_lock;
    CRITICAL_SECTION q_lock;
    CONDITION_VARIABLE q_cv;
    HANDLE q_handles[ZRQ_CLIENT_QUEUE_CAP];
    uint32_t q_head;
    uint32_t q_count;
    int q_stopping;
} SvcState;

static SvcState g_svc;
static HANDLE g_stop_event = NULL;
static SERVICE_STATUS_HANDLE g_svc_status_handle = NULL;
static SERVICE_STATUS g_svc_status;
static uint8_t g_lo[256];

static void init_lo(void) {
    static int done = 0;
    if (done) return;
    for (int i = 0; i < 256; ++i) g_lo[i] = (i >= 'A' && i <= 'Z') ? (uint8_t)(i + 32) : (uint8_t)i;
    done = 1;
}

static void harden_dll_search(void) {
    HMODULE hk = GetModuleHandleA("kernel32.dll");
    if (!hk) return;
    typedef BOOL (WINAPI *SetDefaultDllDirectories_fn)(DWORD);
    SetDefaultDllDirectories_fn fn = (SetDefaultDllDirectories_fn)GetProcAddress(hk, "SetDefaultDllDirectories");
    if (fn) fn(0x00000800u /* LOAD_LIBRARY_SEARCH_SYSTEM32 */);
}

static int is_process_elevated_or_system(void) {
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 1; // Fail-closed assume elevated!
    int elevated = 0;
    TOKEN_ELEVATION te;
    DWORD rl = 0;
    if (GetTokenInformation(tok, TokenElevation, &te, sizeof(te), &rl) && te.TokenIsElevated) {
        elevated = 1;
    }
    CloseHandle(tok);
    if (elevated) return 1;

    SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
    PSID sys_sid = NULL;
    BOOL is_sys = FALSE;
    if (AllocateAndInitializeSid(&nt_auth, 1, SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0, 0, 0, 0, &sys_sid)) {
        CheckTokenMembership(NULL, sys_sid, &is_sys);
        FreeSid(sys_sid);
    }
    return is_sys ? 1 : 0;
}

static int get_current_user_sid_str(char* out, size_t cap) {
    out[0] = '\0';
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 0;
    uint8_t buf[256];
    DWORD rl = 0;
    int ok = 0;
    if (GetTokenInformation(tok, TokenUser, buf, sizeof(buf), &rl)) {
        TOKEN_USER* tu = (TOKEN_USER*)buf;
        LPSTR s = NULL;
        if (ConvertSidToStringSidA(tu->User.Sid, &s) && s) {
            snprintf(out, cap, "%s", s);
            LocalFree(s);
            ok = 1;
        }
    }
    CloseHandle(tok);
    return ok;
}

// Strict overlapped pipe I/O with hard wall-clock deadlines & CancelIoEx on stalled clients
static int pipe_read_exact_deadline(HANDLE hp, HANDLE io_ev, uint8_t* buf, uint32_t n, DWORD total_ms, int* out_timed_out) {
    if (out_timed_out) *out_timed_out = 0;
    uint64_t deadline = GetTickCount64() + (uint64_t)total_ms;
    uint32_t got = 0;
    HANDLE waits[2] = { io_ev, g_stop_event };
    while (got < n) {
        uint64_t now = GetTickCount64();
        if (now >= deadline) {
            if (out_timed_out) *out_timed_out = 1;
            return 0;
        }
        DWORD rem = (DWORD)(deadline - now);
        ResetEvent(io_ev);
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        ov.hEvent = io_ev;
        DWORD br = 0;
        BOOL ok = ReadFile(hp, buf + got, n - got, &br, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return 0;
            DWORD wr = WaitForMultipleObjects(2, waits, FALSE, rem);
            if (wr != WAIT_OBJECT_0) {
                CancelIoEx(hp, &ov);
                GetOverlappedResult(hp, &ov, &br, TRUE);
                if (wr == WAIT_TIMEOUT && out_timed_out) *out_timed_out = 1;
                return 0;
            }
            if (!GetOverlappedResult(hp, &ov, &br, FALSE) || br == 0) return 0;
        } else if (br == 0) {
            return 0;
        }
        got += (uint32_t)br;
    }
    return 1;
}

static int pipe_write_exact_deadline(HANDLE hp, HANDLE io_ev, const uint8_t* buf, uint32_t n, DWORD total_ms, int* out_timed_out) {
    if (out_timed_out) *out_timed_out = 0;
    uint64_t deadline = GetTickCount64() + (uint64_t)total_ms;
    uint32_t sent = 0;
    HANDLE waits[2] = { io_ev, g_stop_event };
    while (sent < n) {
        uint64_t now = GetTickCount64();
        if (now >= deadline) {
            if (out_timed_out) *out_timed_out = 1;
            return 0;
        }
        DWORD rem = (DWORD)(deadline - now);
        ResetEvent(io_ev);
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        ov.hEvent = io_ev;
        DWORD bw = 0;
        BOOL ok = WriteFile(hp, buf + sent, n - sent, &bw, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return 0;
            DWORD wr = WaitForMultipleObjects(2, waits, FALSE, rem);
            if (wr != WAIT_OBJECT_0) {
                CancelIoEx(hp, &ov);
                GetOverlappedResult(hp, &ov, &bw, TRUE);
                if (wr == WAIT_TIMEOUT && out_timed_out) *out_timed_out = 1;
                return 0;
            }
            if (!GetOverlappedResult(hp, &ov, &bw, FALSE) || bw == 0) return 0;
        } else if (bw == 0) {
            return 0;
        }
        sent += (uint32_t)bw;
    }
    return 1;
}

static inline uint16_t rd16(const uint8_t* p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static inline uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t rd64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= ((uint64_t)p[i] << (i * 8));
    return v;
}

static inline uint32_t winft64_to_unix32(uint64_t ft) {
    if (ft < 116444736000000000ULL) return 0;
    uint64_t sec = (ft - 116444736000000000ULL) / 10000000ULL;
    return sec > 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)sec;
}

static inline int has_lnk_ext_c(const char* name, size_t n) {
    if (n < 5) return 0;
    return name[n - 4] == '.'
        && g_lo[(uint8_t)name[n - 3]] == 'l'
        && g_lo[(uint8_t)name[n - 2]] == 'n'
        && g_lo[(uint8_t)name[n - 1]] == 'k';
}

// ============================================================================
// NTFS Raw $MFT Parser (Record 0 + $ATTRIBUTE_LIST 0x20 + $STANDARD_INFO mtime)
// ============================================================================

typedef struct {
    uint64_t vcn_start;
    uint64_t lcn_start;
    uint64_t cluster_len;
} MftExtent;

typedef struct {
    uint64_t base_frn;
    uint64_t size;
} ExtSizePatch;

typedef struct {
    uint64_t lowest_vcn;
    MftExtent* exts;
    size_t cnt;
} DataRunChunk;

static int cmp_data_run_chunk(const void* a, const void* b) {
    uint64_t va = ((const DataRunChunk*)a)->lowest_vcn;
    uint64_t vb = ((const DataRunChunk*)b)->lowest_vcn;
    return (va > vb) - (va < vb);
}

static int apply_usa_fixup(uint8_t* rec, DWORD rec_size, DWORD sector_size) {
    if (rec_size < 48 || sector_size < 512 || (rec_size % sector_size) != 0) return 0;
    if (memcmp(rec, "FILE", 4) != 0) return 0;
    uint16_t usa_off = rd16(rec + 4);
    uint16_t usa_cnt = rd16(rec + 6);
    DWORD sectors = rec_size / sector_size;
    if (usa_cnt < sectors + 1 || (DWORD)usa_off + (DWORD)usa_cnt * 2u > rec_size) return 0;
    uint16_t usn = rd16(rec + usa_off);
    for (DWORD s = 0; s < sectors; ++s) {
        size_t end_off = (size_t)(s + 1) * sector_size - 2;
        if (rd16(rec + end_off) != usn) return 0;
    }
    for (DWORD s = 0; s < sectors; ++s) {
        size_t end_off = (size_t)(s + 1) * sector_size - 2;
        uint16_t orig = rd16(rec + usa_off + 2 + s * 2);
        rec[end_off] = (uint8_t)(orig & 0xFFu);
        rec[end_off + 1] = (uint8_t)(orig >> 8);
    }
    return 1;
}

static int decode_runlist_at(const uint8_t* run, size_t run_max, uint64_t start_vcn, MftExtent** out_exts, size_t* out_count) {
    size_t cap = 64, cnt = 0;
    MftExtent* exts = (MftExtent*)malloc(cap * sizeof(MftExtent));
    if (!exts) return 0;
    size_t pos = 0;
    int64_t cur_lcn = 0;
    uint64_t cur_vcn = start_vcn;
    while (pos < run_max && run[pos] != 0) {
        uint8_t hdr = run[pos++];
        uint8_t len_sz = hdr & 0x0Fu;
        uint8_t off_sz = (hdr >> 4) & 0x0Fu;
        if (len_sz == 0 || len_sz > 8 || off_sz > 8 || pos + len_sz + off_sz > run_max) { free(exts); return 0; }
        uint64_t clen = 0;
        for (uint8_t i = 0; i < len_sz; ++i) clen |= ((uint64_t)run[pos + i] << (i * 8));
        pos += len_sz;
        if (off_sz > 0) {
            uint64_t u = 0;
            for (uint8_t i = 0; i < off_sz; ++i) u |= ((uint64_t)run[pos + i] << (i * 8));
            if (off_sz < 8 && (run[pos + off_sz - 1] & 0x80u)) u |= (~0ULL << (off_sz * 8));
            pos += off_sz;
            cur_lcn += (int64_t)u;
            if (cur_lcn < 0) { free(exts); return 0; }
            if (cnt == cap) {
                cap *= 2;
                MftExtent* ne = (MftExtent*)realloc(exts, cap * sizeof(MftExtent));
                if (!ne) { free(exts); return 0; }
                exts = ne;
            }
            exts[cnt].vcn_start = cur_vcn;
            exts[cnt].lcn_start = (uint64_t)cur_lcn;
            exts[cnt].cluster_len = clen;
            cnt++;
        }
        cur_vcn += clen;
    }
    if (cnt == 0) { free(exts); return 0; }
    *out_exts = exts;
    *out_count = cnt;
    return 1;
}

typedef struct {
    int has_name;
    uint8_t name_ns;
    uint64_t parent_frn;
    char name_utf8[768];
    uint16_t name_len;
    int has_size;
    uint64_t data_size;
    uint32_t mtime;
    int has_si_mtime;
    uint64_t base_frn;
    uint8_t is_dir;
    uint8_t in_use;
} ParsedRecord;

static int parse_mft_record_ex(uint8_t* rec, DWORD rec_size, DWORD sector_size, int do_fixup, ParsedRecord* out) {
    memset(out, 0, sizeof(*out));
    if (rec_size < 48 || memcmp(rec, "FILE", 4) != 0) return 0;
    if (do_fixup > 0) { if (!apply_usa_fixup(rec, rec_size, sector_size)) return 0; }
    else if (do_fixup < 0) { apply_usa_fixup(rec, rec_size, sector_size); }

    uint16_t flags = rd16(rec + 22);
    if ((flags & 0x01u) == 0) return 0;
    out->in_use = 1;
    out->is_dir = (flags & 0x02u) ? 1 : 0;
    out->base_frn = rd64(rec + 32) & 0x0000FFFFFFFFFFFFULL;
    out->name_ns = 255;

    uint16_t aoff = rd16(rec + 20);
    while ((DWORD)aoff + 16 <= rec_size) {
        uint32_t atype = rd32(rec + aoff);
        if (atype == 0xFFFFFFFFu) break;
        uint32_t alen = rd32(rec + aoff + 4);
        if (alen < 16 || (DWORD)aoff + alen > rec_size) break;
        uint8_t non_res = rec[aoff + 8];
        uint8_t aname_len = rec[aoff + 9];

        if (atype == 0x10u && non_res == 0) { // $STANDARD_INFORMATION -> authoritative modified time!
            uint32_t vlen = rd32(rec + aoff + 16);
            uint16_t voff = rd16(rec + aoff + 20);
            if ((DWORD)voff + 16 <= alen && vlen >= 16) {
                out->mtime = winft64_to_unix32(rd64(rec + aoff + voff + 8));
                out->has_si_mtime = 1;
            }
        } else if (atype == 0x30u && non_res == 0) { // $FILE_NAME
            uint32_t vlen = rd32(rec + aoff + 16);
            uint16_t voff = rd16(rec + aoff + 20);
            if ((DWORD)voff + 66 <= alen && (DWORD)voff + vlen <= alen) {
                const uint8_t* fn = rec + aoff + voff;
                uint8_t nchars = fn[64];
                uint8_t ns = fn[65];
                if (nchars > 0 && 66u + (uint32_t)nchars * 2u <= vlen) {
                    int take = !out->has_name || (out->name_ns == 2 && ns != 2);
                    if (take) {
                        int ulen = WideCharToMultiByte(CP_UTF8, 0, (const WCHAR*)(fn + 66), (int)nchars, out->name_utf8, (int)sizeof(out->name_utf8) - 1, NULL, NULL);
                        if (ulen > 0) {
                            out->name_utf8[ulen] = '\0';
                            out->name_len = (uint16_t)ulen;
                            out->parent_frn = rd64(fn) & 0x0000FFFFFFFFFFFFULL;
                            out->name_ns = ns;
                            out->has_name = 1;
                            if (!out->has_si_mtime) out->mtime = winft64_to_unix32(rd64(fn + 16));
                        }
                    }
                }
            }
        } else if (atype == 0x80u && aname_len == 0) { // Unnamed $DATA
            if (non_res == 0 && alen >= 24) {
                out->data_size = (uint64_t)rd32(rec + aoff + 16);
                out->has_size = 1;
            } else if (non_res != 0 && alen >= 56 && rd64(rec + aoff + 16) == 0) {
                out->data_size = rd64(rec + aoff + 48);
                out->has_size = 1;
            }
        }
        aoff = (uint16_t)(aoff + alen);
    }
    return 1;
}

static int query_single_mft_meta(Zrqs2Volume* v, uint64_t frn, uint64_t* size_out, uint32_t* mtime_out) {
    if (!v->h_vol_query || v->h_vol_query == INVALID_HANDLE_VALUE || v->bytes_per_record == 0) return 0;
    NTFS_FILE_RECORD_INPUT_BUFFER inb;
    inb.FileReferenceNumber.QuadPart = (LONGLONG)frn;
    DWORD out_cap = sizeof(NTFS_FILE_RECORD_OUTPUT_BUFFER) + v->bytes_per_record + 64;
    uint8_t stack_buf[4096];
    uint8_t* buf = out_cap <= sizeof(stack_buf) ? stack_buf : (uint8_t*)malloc(out_cap);
    if (!buf) return 0;
    DWORD br = 0;
    int ok = 0;
    if (DeviceIoControl(v->h_vol_query, FSCTL_GET_NTFS_FILE_RECORD, &inb, sizeof(inb), buf, out_cap, &br, NULL)) {
        NTFS_FILE_RECORD_OUTPUT_BUFFER* ob = (NTFS_FILE_RECORD_OUTPUT_BUFFER*)buf;
        uint64_t got_frn = ((uint64_t)ob->FileReferenceNumber.QuadPart) & 0x0000FFFFFFFFFFFFULL;
        if (got_frn == frn && ob->FileRecordLength >= v->bytes_per_record) {
            ParsedRecord pr;
            if (parse_mft_record_ex(ob->FileRecordBuffer, v->bytes_per_record, v->bytes_per_sector, -1, &pr)) {
                if (pr.has_size && size_out) *size_out = pr.data_size;
                if (pr.mtime && mtime_out) *mtime_out = pr.mtime;
                ok = pr.has_size;
            }
        }
    }
    if (buf != stack_buf) free(buf);
    return ok;
}

static void collect_record_data_chunks(const uint8_t* rec, DWORD rec_sz, DataRunChunk** chunks, size_t* n_chunks, size_t* cap_chunks) {
    if (rec_sz < 48 || memcmp(rec, "FILE", 4) != 0) return;
    uint16_t aoff = rd16(rec + 20);
    while ((DWORD)aoff + 16 <= rec_sz) {
        uint32_t atype = rd32(rec + aoff);
        if (atype == 0xFFFFFFFFu) break;
        uint32_t alen = rd32(rec + aoff + 4);
        if (alen < 16 || (DWORD)aoff + alen > rec_sz) break;
        if (atype == 0x80u && rec[aoff + 8] == 1 && rec[aoff + 9] == 0 && alen >= 64) {
            uint64_t lowest_vcn = rd64(rec + aoff + 16);
            uint16_t roff = rd16(rec + aoff + 32);
            int dup = 0;
            for (size_t i = 0; i < *n_chunks; ++i) if ((*chunks)[i].lowest_vcn == lowest_vcn) { dup = 1; break; }
            if (!dup && roff < alen) {
                MftExtent* ex = NULL; size_t ec = 0;
                if (decode_runlist_at(rec + aoff + roff, alen - roff, lowest_vcn, &ex, &ec) && ec > 0) {
                    if (*n_chunks == *cap_chunks) {
                        size_t nc = *cap_chunks ? *cap_chunks * 2 : 16;
                        DataRunChunk* nch = (DataRunChunk*)realloc(*chunks, nc * sizeof(DataRunChunk));
                        if (!nch) { free(ex); return; }
                        *chunks = nch; *cap_chunks = nc;
                    }
                    (*chunks)[*n_chunks].lowest_vcn = lowest_vcn;
                    (*chunks)[*n_chunks].exts = ex;
                    (*chunks)[*n_chunks].cnt = ec;
                    (*n_chunks)++;
                }
            }
        }
        aoff = (uint16_t)(aoff + alen);
    }
}

static int resolve_mft_extents_from_volume(HANDLE hVol, const NTFS_VOLUME_DATA_BUFFER* vd, MftExtent** out_exts, size_t* out_cnt) {
    DWORD rec_sz = vd->BytesPerFileRecordSegment, sec_sz = vd->BytesPerSector, clus_sz = vd->BytesPerCluster, br = 0;
    uint8_t* rec0 = (uint8_t*)malloc(rec_sz);
    if (!rec0) return 0;
    LARGE_INTEGER off0;
    off0.QuadPart = vd->MftStartLcn.QuadPart * (LONGLONG)clus_sz;
    if (!SetFilePointerEx(hVol, off0, NULL, FILE_BEGIN) || !ReadFile(hVol, rec0, rec_sz, &br, NULL) || br != rec_sz || !apply_usa_fixup(rec0, rec_sz, sec_sz)) {
        free(rec0); return 0;
    }

    DataRunChunk* chunks = NULL; size_t n_chunks = 0, cap_chunks = 0;
    collect_record_data_chunks(rec0, rec_sz, &chunks, &n_chunks, &cap_chunks);

    uint64_t* ext_frns = NULL; size_t n_ext_frns = 0, cap_ext_frns = 0;
    uint16_t aoff = rd16(rec0 + 20);
    while ((DWORD)aoff + 16 <= rec_sz) {
        uint32_t atype = rd32(rec0 + aoff);
        if (atype == 0xFFFFFFFFu) break;
        uint32_t alen = rd32(rec0 + aoff + 4);
        if (alen < 16 || (DWORD)aoff + alen > rec_sz) break;
        if (atype == 0x20u) {
            const uint8_t* al_buf = NULL; uint8_t* al_owned = NULL; size_t al_len = 0;
            if (rec0[aoff + 8] == 0) {
                uint32_t vlen = rd32(rec0 + aoff + 16); uint16_t voff = rd16(rec0 + aoff + 20);
                if ((DWORD)voff + vlen <= alen) { al_buf = rec0 + aoff + voff; al_len = vlen; }
            } else if (alen >= 64) {
                uint64_t real_sz = rd64(rec0 + aoff + 48); uint16_t roff = rd16(rec0 + aoff + 32);
                MftExtent* al_exts = NULL; size_t al_ec = 0;
                if (real_sz > 0 && real_sz <= 4ULL * 1024ULL * 1024ULL && roff < alen
                    && decode_runlist_at(rec0 + aoff + roff, alen - roff, 0, &al_exts, &al_ec)) {
                    size_t alloc_sz = (size_t)(((real_sz + clus_sz - 1) / clus_sz) * clus_sz);
                    al_owned = (uint8_t*)VirtualAlloc(NULL, alloc_sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                    if (al_owned) {
                        size_t copied = 0; int rd_ok = 1;
                        for (size_t ei = 0; ei < al_ec && copied < alloc_sz; ++ei) {
                            uint64_t eb = al_exts[ei].cluster_len * (uint64_t)clus_sz;
                            if (eb > alloc_sz - copied) eb = alloc_sz - copied;
                            LARGE_INTEGER pos; pos.QuadPart = (LONGLONG)(al_exts[ei].lcn_start * (uint64_t)clus_sz);
                            DWORD got = 0;
                            if (!SetFilePointerEx(hVol, pos, NULL, FILE_BEGIN) || !ReadFile(hVol, al_owned + copied, (DWORD)eb, &got, NULL) || got < eb) { rd_ok = 0; break; }
                            copied += got;
                        }
                        if (rd_ok && copied >= (size_t)real_sz) { al_buf = al_owned; al_len = (size_t)real_sz; }
                    }
                    free(al_exts);
                }
            }
            if (al_buf && al_len >= 26) {
                size_t pos = 0;
                while (pos + 26 <= al_len) {
                    uint32_t etype = rd32(al_buf + pos); uint16_t elen = rd16(al_buf + pos + 4); uint8_t enamelen = al_buf[pos + 6];
                    if (elen < 26 || pos + elen > al_len) break;
                    uint64_t efrn = rd64(al_buf + pos + 16) & 0x0000FFFFFFFFFFFFULL;
                    if (etype == 0x80u && enamelen == 0 && efrn != 0) {
                        int seen = 0;
                        for (size_t k = 0; k < n_ext_frns; ++k) if (ext_frns[k] == efrn) { seen = 1; break; }
                        if (!seen) {
                            if (n_ext_frns == cap_ext_frns) {
                                size_t nc = cap_ext_frns ? cap_ext_frns * 2 : 16;
                                uint64_t* nf = (uint64_t*)realloc(ext_frns, nc * sizeof(uint64_t));
                                if (!nf) break;
                                ext_frns = nf; cap_ext_frns = nc;
                            }
                            ext_frns[n_ext_frns++] = efrn;
                        }
                    }
                    pos += elen;
                }
            }
            if (al_owned) VirtualFree(al_owned, 0, MEM_RELEASE);
        }
        aoff = (uint16_t)(aoff + alen);
    }
    free(rec0);

    if (n_ext_frns > 0) {
        DWORD out_cap = sizeof(NTFS_FILE_RECORD_OUTPUT_BUFFER) + rec_sz + 64;
        uint8_t* fbuf = (uint8_t*)malloc(out_cap);
        if (fbuf) {
            for (size_t i = 0; i < n_ext_frns; ++i) {
                NTFS_FILE_RECORD_INPUT_BUFFER inb;
                inb.FileReferenceNumber.QuadPart = (LONGLONG)ext_frns[i];
                DWORD fbr = 0;
                if (DeviceIoControl(hVol, FSCTL_GET_NTFS_FILE_RECORD, &inb, sizeof(inb), fbuf, out_cap, &fbr, NULL)) {
                    NTFS_FILE_RECORD_OUTPUT_BUFFER* ob = (NTFS_FILE_RECORD_OUTPUT_BUFFER*)fbuf;
                    if ((((uint64_t)ob->FileReferenceNumber.QuadPart) & 0x0000FFFFFFFFFFFFULL) == ext_frns[i] && ob->FileRecordLength >= rec_sz) {
                        apply_usa_fixup(ob->FileRecordBuffer, rec_sz, sec_sz);
                        collect_record_data_chunks(ob->FileRecordBuffer, rec_sz, &chunks, &n_chunks, &cap_chunks);
                    }
                }
            }
            free(fbuf);
        }
        free(ext_frns);
    }
    if (n_chunks == 0) { free(chunks); return 0; }
    qsort(chunks, n_chunks, sizeof(DataRunChunk), cmp_data_run_chunk);
    size_t total_exts = 0;
    for (size_t i = 0; i < n_chunks; ++i) total_exts += chunks[i].cnt;
    MftExtent* flat = (MftExtent*)malloc(total_exts * sizeof(MftExtent));
    if (!flat) { for (size_t i = 0; i < n_chunks; ++i) free(chunks[i].exts); free(chunks); return 0; }
    size_t dst = 0;
    for (size_t i = 0; i < n_chunks; ++i) { memcpy(flat + dst, chunks[i].exts, chunks[i].cnt * sizeof(MftExtent)); dst += chunks[i].cnt; free(chunks[i].exts); }
    free(chunks);
    if (total_exts == 0 || flat[0].vcn_start != 0) { free(flat); return 0; }
    *out_exts = flat;
    *out_cnt = total_exts;
    return 1;
}

static int build_snapshot_raw_mft(Zrqs2Volume* v, HANDLE hVol, const char* snap_path, uint64_t jid, int64_t high_usn) {
    NTFS_VOLUME_DATA_BUFFER vd;
    DWORD br = 0;
    if (!DeviceIoControl(hVol, FSCTL_GET_NTFS_VOLUME_DATA, NULL, 0, &vd, sizeof(vd), &br, NULL)) return 0;
    DWORD rec_sz = vd.BytesPerFileRecordSegment, sec_sz = vd.BytesPerSector, clus_sz = vd.BytesPerCluster;
    if ((rec_sz != 1024 && rec_sz != 4096) || sec_sz < 512 || clus_sz < rec_sz) return 0;
    v->bytes_per_sector = sec_sz;
    v->bytes_per_cluster = clus_sz;
    v->bytes_per_record = rec_sz;

    MftExtent* exts = NULL; size_t ext_cnt = 0;
    if (!resolve_mft_extents_from_volume(hVol, &vd, &exts, &ext_cnt)) return 0;

    uint64_t max_records = (uint64_t)vd.MftValidDataLength.QuadPart / (uint64_t)rec_sz;
    if (max_records == 0 || max_records > 30000000ULL) { free(exts); return 0; }

    size_t cap = (size_t)(max_records < 262144 ? 262144 : (max_records * 3) / 4);
    Zrqs2StageNode* stage = (Zrqs2StageNode*)malloc(cap * sizeof(Zrqs2StageNode));
    size_t slen = 0;
    Zrqs2Arena arena = {0};
    if (!stage || !zrqs2_arena_init(&arena, 16 * 1024 * 1024)) { free(stage); free(exts); return 0; }

    ExtSizePatch* patches = NULL; size_t patches_len = 0, patches_cap = 0;
    const size_t CHUNK_BYTES = 4 * 1024 * 1024;
    uint8_t* chunk = (uint8_t*)VirtualAlloc(NULL, CHUNK_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!chunk) { free(stage); free(arena.data); free(exts); return 0; }

    for (size_t ei = 0; ei < ext_cnt; ++ei) {
        uint64_t rec_num = (exts[ei].vcn_start * (uint64_t)clus_sz) / (uint64_t)rec_sz;
        if (rec_num >= max_records) break;
        uint64_t ext_bytes = exts[ei].cluster_len * (uint64_t)clus_sz;
        uint64_t vol_off = exts[ei].lcn_start * (uint64_t)clus_sz;
        uint64_t done = 0;
        while (done < ext_bytes && rec_num < max_records) {
            uint64_t rem = ext_bytes - done;
            uint64_t max_rem = (max_records - rec_num) * (uint64_t)rec_sz;
            if (rem > max_rem) rem = ((max_rem + clus_sz - 1) / clus_sz) * clus_sz;
            DWORD to_read = (DWORD)(rem > CHUNK_BYTES ? CHUNK_BYTES : rem);
            LARGE_INTEGER seek_pos; seek_pos.QuadPart = (LONGLONG)(vol_off + done);
            if (!SetFilePointerEx(hVol, seek_pos, NULL, FILE_BEGIN) || !ReadFile(hVol, chunk, to_read, &br, NULL) || br < rec_sz) break;
            DWORD usable = (br / rec_sz) * rec_sz;
            for (DWORD ro = 0; ro < usable && rec_num < max_records; ro += rec_sz, rec_num++) {
                if (rec_num < 16) continue;
                ParsedRecord pr;
                if (!parse_mft_record_ex(chunk + ro, rec_sz, sec_sz, 1, &pr)) continue;
                if (pr.base_frn != 0) {
                    if (pr.has_size && pr.data_size > 0) {
                        if (patches_len == patches_cap) {
                            size_t nc = patches_cap ? patches_cap * 2 : 4096;
                            ExtSizePatch* np = (ExtSizePatch*)realloc(patches, nc * sizeof(ExtSizePatch));
                            if (np) { patches = np; patches_cap = nc; }
                        }
                        if (patches_len < patches_cap) { patches[patches_len].base_frn = pr.base_frn; patches[patches_len].size = pr.data_size; patches_len++; }
                    }
                    continue;
                }
                if (!pr.has_name) continue;
                uint32_t noff = zrqs2_arena_push(&arena, pr.name_utf8, pr.name_len);
                if (noff == UINT32_MAX) continue;
                if (slen == cap) {
                    size_t nc = cap * 2;
                    Zrqs2StageNode* ns = (Zrqs2StageNode*)realloc(stage, nc * sizeof(Zrqs2StageNode));
                    if (!ns) break;
                    stage = ns; cap = nc;
                }
                Zrqs2StageNode* sn = &stage[slen++];
                sn->frn = rec_num;
                sn->parent_frn = pr.parent_frn;
                sn->size = pr.is_dir ? 0 : pr.data_size;
                sn->mtime = pr.mtime;
                sn->name_off = noff;
                sn->name_len = pr.name_len;
                sn->flags = 2u | (pr.is_dir ? 1u : 0u) | (!pr.is_dir && has_lnk_ext_c(pr.name_utf8, pr.name_len) ? 4u : 0u);
                sn->pad = 0;
            }
            done += usable;
            if (br < to_read) break;
        }
    }
    VirtualFree(chunk, 0, MEM_RELEASE);
    free(exts);

    // Patch extension record sizes via temporary FRN lookup if any patches exist
    if (patches_len > 0) {
        size_t max_frn_slot = slen < 1024 ? 2048 : (slen * 2);
        size_t p2 = 2048; while (p2 < max_frn_slot && p2 < (1ULL << 25)) p2 *= 2;
        uint64_t* pk = (uint64_t*)calloc(p2, sizeof(uint64_t));
        uint32_t* pv = (uint32_t*)calloc(p2, sizeof(uint32_t));
        if (pk && pv) {
            size_t pm = p2 - 1;
            for (size_t i = 0; i < slen; ++i) {
                uint64_t k = stage[i].frn;
                size_t idx = (size_t)((k * 0xff51afd7ed558ccdULL) >> 32) & pm;
                while (pv[idx] != 0 && pk[idx] != k) idx = (idx + 1) & pm;
                pk[idx] = k; pv[idx] = (uint32_t)(i + 1);
            }
            for (size_t i = 0; i < patches_len; ++i) {
                uint64_t k = patches[i].base_frn;
                size_t idx = (size_t)((k * 0xff51afd7ed558ccdULL) >> 32) & pm;
                while (pv[idx] != 0) {
                    if (pk[idx] == k) {
                        uint32_t si = pv[idx] - 1;
                        if (!(stage[si].flags & 1u) && stage[si].size == 0) stage[si].size = patches[i].size;
                        break;
                    }
                    idx = (idx + 1) & pm;
                }
            }
        }
        free(pk); free(pv);
    }
    free(patches);

    int ok = zrqs2_write_snapshot(snap_path, v->drive, ZRQS2_MODE_RAW_MFT, jid, high_usn, stage, slen, arena.data, 1);
    free(stage);
    free(arena.data);
    return ok;
}

// ============================================================================
// Live Watchers: (1) NTFS USN Journal with Rollover Recovery & Auto-Compact
//                (2) ReFS / Removable / Unprivileged ReadDirectoryChangesW
// ============================================================================

static int load_or_rebuild_volume(Zrqs2Volume* v, int force_rebuild);

static DWORD WINAPI usn_watcher_thread(LPVOID arg) {
    Zrqs2Volume* v = (Zrqs2Volume*)arg;
    if (v->journal_id == 0) return 0;

    char vol_path[16];
    snprintf(vol_path, sizeof(vol_path), "\\\\.\\%c:", v->drive);
    HANDLE hUsn = CreateFileA(vol_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (hUsn == INVALID_HANDLE_VALUE) return 0;

    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    uint8_t* buf = (uint8_t*)malloc(64 * 1024);
    if (!ev || !buf) { if (ev) CloseHandle(ev); free(buf); CloseHandle(hUsn); return 0; }

    READ_USN_JOURNAL_DATA_V0 rujd;
    memset(&rujd, 0, sizeof(rujd));
    rujd.StartUsn = v->next_usn;
    rujd.ReasonMask = USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE | USN_REASON_RENAME_NEW_NAME
        | USN_REASON_DATA_OVERWRITE | USN_REASON_DATA_EXTEND | USN_REASON_DATA_TRUNCATION | USN_REASON_CLOSE;
    rujd.ReturnOnlyOnClose = 1;
    rujd.BytesToWaitFor = 1;
    rujd.UsnJournalID = v->journal_id;

    char utf8[1024];
    HANDLE waits[2] = { ev, g_stop_event };

    while (WaitForSingleObject(g_stop_event, 0) == WAIT_TIMEOUT && !v->stop_watch) {
        if (v->needs_compact) {
            AcquireSRWLockExclusive(&v->rwlock);
            zrqs2_vol_compact(v);
            ReleaseSRWLockExclusive(&v->rwlock);
            EmptyWorkingSet(GetCurrentProcess());
        }
        ResetEvent(ev);
        OVERLAPPED ov; memset(&ov, 0, sizeof(ov)); ov.hEvent = ev;
        DWORD br = 0;
        BOOL ok = DeviceIoControl(hUsn, FSCTL_READ_USN_JOURNAL, &rujd, sizeof(rujd), buf, 64 * 1024, &br, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (wr != WAIT_OBJECT_0) {
                    CancelIoEx(hUsn, &ov);
                    GetOverlappedResult(hUsn, &ov, &br, TRUE);
                    break;
                }
                if (!GetOverlappedResult(hUsn, &ov, &br, FALSE)) { err = GetLastError(); }
                else err = ERROR_SUCCESS;
            }
            if (err == ERROR_JOURNAL_ENTRY_DELETED || err == ERROR_JOURNAL_DELETE_IN_PROGRESS || err == ERROR_JOURNAL_NOT_ACTIVE) {
                // Automatic USN journal rollover recovery: rebuild volume cleanly & swap snapshot!
                v->rollovers++;
                load_or_rebuild_volume(v, 1);
                rujd.StartUsn = v->next_usn;
                rujd.UsnJournalID = v->journal_id;
                continue;
            }
            if (err != ERROR_SUCCESS) {
                if (WaitForSingleObject(g_stop_event, 2000) != WAIT_TIMEOUT) break;
                continue;
            }
        }
        if (br <= sizeof(USN)) continue;
        rujd.StartUsn = *(USN*)buf;
        v->next_usn = rujd.StartUsn;

        DWORD offset = sizeof(USN);
        while (offset + sizeof(USN_RECORD_V2) <= br) {
            USN_RECORD_V2* rec = (USN_RECORD_V2*)(buf + offset);
            if (rec->RecordLength == 0 || offset + rec->RecordLength > br) break;
            if (rec->MajorVersion == 2 && rec->FileNameLength > 0) {
                uint64_t frn = rec->FileReferenceNumber & 0x0000FFFFFFFFFFFFULL;
                uint64_t pfrn = rec->ParentFileReferenceNumber & 0x0000FFFFFFFFFFFFULL;
                uint8_t is_dir = (rec->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
                uint32_t reason = rec->Reason;
                if (reason & USN_REASON_FILE_DELETE) {
                    AcquireSRWLockExclusive(&v->rwlock);
                    zrqs2_vol_apply_delete(v, frn);
                    ReleaseSRWLockExclusive(&v->rwlock);
                } else {
                    int ulen = WideCharToMultiByte(CP_UTF8, 0, (const WCHAR*)((uint8_t*)rec + rec->FileNameOffset), rec->FileNameLength / 2, utf8, (int)sizeof(utf8) - 1, NULL, NULL);
                    if (ulen > 0) {
                        utf8[ulen] = '\0';
                        uint64_t new_sz = 0; uint32_t new_mt = 0; int got_sz = 0;
                        if (!is_dir && v->mode == ZRQS2_MODE_RAW_MFT) got_sz = query_single_mft_meta(v, frn, &new_sz, &new_mt);
                        AcquireSRWLockExclusive(&v->rwlock);
                        zrqs2_vol_apply_upsert(v, frn, pfrn, utf8, (uint16_t)ulen, is_dir, new_sz, got_sz, new_mt, new_mt != 0);
                        ReleaseSRWLockExclusive(&v->rwlock);
                    }
                }
            }
            offset += rec->RecordLength;
        }
    }

    CloseHandle(ev);
    free(buf);
    CloseHandle(hUsn);
    return 0;
}

static DWORD WINAPI rdc_watcher_thread(LPVOID arg) {
    Zrqs2Volume* v = (Zrqs2Volume*)arg;
    WCHAR wroot[512];
    if (v->root_prefix[0]) MultiByteToWideChar(CP_UTF8, 0, v->root_prefix, -1, wroot, 511);
    else _snwprintf(wroot, 511, L"%c:\\", v->drive);

    HANDLE hDir = CreateFileW(wroot, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    if (hDir == INVALID_HANDLE_VALUE) return 0;

    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    uint8_t* buf = (uint8_t*)malloc(64 * 1024);
    if (!ev || !buf) { if (ev) CloseHandle(ev); free(buf); CloseHandle(hDir); return 0; }

    HANDLE waits[2] = { ev, g_stop_event };
    char pending_old_rel[1024] = "";

    while (WaitForSingleObject(g_stop_event, 0) == WAIT_TIMEOUT && !v->stop_watch) {
        ResetEvent(ev);
        OVERLAPPED ov; memset(&ov, 0, sizeof(ov)); ov.hEvent = ev;
        DWORD br = 0;
        BOOL ok = ReadDirectoryChangesW(
            hDir, buf, 64 * 1024, TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
            &br, &ov, NULL
        );
        if (!ok) {
            if (WaitForSingleObject(g_stop_event, 1500) != WAIT_TIMEOUT) break;
            continue;
        }
        DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (wr != WAIT_OBJECT_0) {
            CancelIoEx(hDir, &ov);
            GetOverlappedResult(hDir, &ov, &br, TRUE);
            break;
        }
        if (!GetOverlappedResult(hDir, &ov, &br, FALSE) || br == 0) continue;

        DWORD off = 0;
        while (off < br) {
            FILE_NOTIFY_INFORMATION* fni = (FILE_NOTIFY_INFORMATION*)(buf + off);
            char rel_u8[1024];
            int ulen = WideCharToMultiByte(CP_UTF8, 0, fni->FileName, (int)(fni->FileNameLength / sizeof(WCHAR)), rel_u8, (int)sizeof(rel_u8) - 1, NULL, NULL);
            if (ulen > 0) {
                rel_u8[ulen] = '\0';
                if (fni->Action == FILE_ACTION_REMOVED) {
                    AcquireSRWLockExclusive(&v->rwlock);
                    zrqs2_vol_apply_path_delete(v, rel_u8);
                    ReleaseSRWLockExclusive(&v->rwlock);
                } else if (fni->Action == FILE_ACTION_RENAMED_OLD_NAME) {
                    snprintf(pending_old_rel, sizeof(pending_old_rel), "%s", rel_u8);
                } else if (fni->Action == FILE_ACTION_RENAMED_NEW_NAME && pending_old_rel[0] != '\0') {
                    AcquireSRWLockExclusive(&v->rwlock);
                    zrqs2_vol_apply_path_rename(v, pending_old_rel, rel_u8);
                    ReleaseSRWLockExclusive(&v->rwlock);
                    pending_old_rel[0] = '\0';
                } else if (fni->Action == FILE_ACTION_ADDED || fni->Action == FILE_ACTION_MODIFIED) {
                    char full[1280];
                    if (v->root_prefix[0]) snprintf(full, sizeof(full), "%s\\%s", v->root_prefix, rel_u8);
                    else snprintf(full, sizeof(full), "%c:\\%s", v->drive, rel_u8);
                    WCHAR wfull[1280];
                    MultiByteToWideChar(CP_UTF8, 0, full, -1, wfull, 1279);
                    WIN32_FILE_ATTRIBUTE_DATA fad;
                    if (GetFileAttributesExW(wfull, GetFileExInfoStandard, &fad)) {
                        uint8_t is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
                        uint64_t sz = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
                        uint64_t ft = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
                        uint32_t mt = winft64_to_unix32(ft);
                        AcquireSRWLockExclusive(&v->rwlock);
                        zrqs2_vol_apply_path_upsert(v, rel_u8, is_dir, sz, mt);
                        ReleaseSRWLockExclusive(&v->rwlock);
                    }
                }
            }
            if (fni->NextEntryOffset == 0) break;
            off += fni->NextEntryOffset;
        }
    }

    CloseHandle(ev);
    free(buf);
    CloseHandle(hDir);
    return 0;
}

static int load_or_rebuild_volume(Zrqs2Volume* v, int force_rebuild) {
    char snap_path[512];
    if (v->root_prefix[0]) {
        snprintf(snap_path, sizeof(snap_path), "%s\\watch_dir.zrqs2", g_svc.cache_dir);
    } else {
        snprintf(snap_path, sizeof(snap_path), "%s\\vol_%c.zrqs2", g_svc.cache_dir, v->drive);
    }

    // 1. Custom directory watch mode (unprivileged / isolated testing)
    if (v->root_prefix[0]) {
        uint64_t cnt = 0;
        if (!zrqs2_build_from_dirwalk(v->root_prefix, v->drive, snap_path, &cnt)) return 0;
        AcquireSRWLockExclusive(&v->rwlock);
        int ok = zrqs2_map_snapshot(v, snap_path);
        ReleaseSRWLockExclusive(&v->rwlock);
        return ok;
    }

    char root[8] = { v->drive, ':', '\\', '\0' };
    char fs_name[16] = "UNKNOWN";
    GetVolumeInformationA(root, NULL, 0, NULL, NULL, NULL, fs_name, sizeof(fs_name));
    int vol_idx = (int)(v - g_svc.vols);
    if (vol_idx >= 0 && vol_idx < ZRQS2_MAX_VOLUMES) snprintf(g_svc.fs_names[vol_idx], sizeof(g_svc.fs_names[vol_idx]), "%s", fs_name);

    // 2. NTFS fast path (Raw $MFT + cached snapshot reload + USN catch-up)
    if (_stricmp(fs_name, "NTFS") == 0) {
        char vol_path[16];
        snprintf(vol_path, sizeof(vol_path), "\\\\.\\%c:", v->drive);
        HANDLE hVol = CreateFileA(vol_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        if (hVol != INVALID_HANDLE_VALUE) {
            USN_JOURNAL_DATA_V0 ujd;
            memset(&ujd, 0, sizeof(ujd));
            DWORD br = 0;
            if (!DeviceIoControl(hVol, FSCTL_QUERY_USN_JOURNAL, NULL, 0, &ujd, sizeof(ujd), &br, NULL)) {
                if (GetLastError() == ERROR_JOURNAL_NOT_ACTIVE) {
                    CREATE_USN_JOURNAL_DATA cujd;
                    cujd.MaximumSize = 32ULL * 1024ULL * 1024ULL;
                    cujd.AllocationDelta = 4ULL * 1024ULL * 1024ULL;
                    if (DeviceIoControl(hVol, FSCTL_CREATE_USN_JOURNAL, &cujd, sizeof(cujd), NULL, 0, &br, NULL)) {
                        DeviceIoControl(hVol, FSCTL_QUERY_USN_JOURNAL, NULL, 0, &ujd, sizeof(ujd), &br, NULL);
                    }
                }
            }
            // Instant cold restart: check if cached ZRQS2 snapshot matches live USN Journal ID & hasn't rolled over!
            if (!force_rebuild && ujd.UsnJournalID != 0) {
                Zrqs2Volume tmp_check;
                memset(&tmp_check, 0, sizeof(tmp_check));
                if (zrqs2_map_snapshot(&tmp_check, snap_path)) {
                    int valid_cache = (tmp_check.base.hdr->journal_id == ujd.UsnJournalID && tmp_check.base.hdr->saved_usn >= ujd.FirstUsn);
                    zrqs2_unmap_volume(&tmp_check);
                    if (valid_cache) {
                        NTFS_VOLUME_DATA_BUFFER vd;
                        if (DeviceIoControl(hVol, FSCTL_GET_NTFS_VOLUME_DATA, NULL, 0, &vd, sizeof(vd), &br, NULL)) {
                            v->bytes_per_sector = vd.BytesPerSector;
                            v->bytes_per_cluster = vd.BytesPerCluster;
                            v->bytes_per_record = vd.BytesPerFileRecordSegment;
                        }
                        AcquireSRWLockExclusive(&v->rwlock);
                        int mapped = zrqs2_map_snapshot(v, snap_path);
                        ReleaseSRWLockExclusive(&v->rwlock);
                        if (mapped) {
                            if (v->h_vol_query && v->h_vol_query != INVALID_HANDLE_VALUE) CloseHandle(v->h_vol_query);
                            v->h_vol_query = hVol;
                            return 1;
                        }
                    }
                }
            }
            // Full Raw $MFT build into compact ZRQS2 snapshot (then unmap old -> atomic replace -> map new!)
            char stage_snap[540];
            snprintf(stage_snap, sizeof(stage_snap), "%s.build", snap_path);
            if (build_snapshot_raw_mft(v, hVol, stage_snap, ujd.UsnJournalID, ujd.NextUsn)) {
                AcquireSRWLockExclusive(&v->rwlock);
                zrqs2_unmap_volume(v);
                MoveFileExA(stage_snap, snap_path, MOVEFILE_REPLACE_EXISTING);
                int mapped = zrqs2_map_snapshot(v, snap_path);
                ReleaseSRWLockExclusive(&v->rwlock);
                if (mapped) {
                    if (v->h_vol_query && v->h_vol_query != INVALID_HANDLE_VALUE) CloseHandle(v->h_vol_query);
                    v->h_vol_query = hVol;
                    return 1;
                }
            }
            DeleteFileA(stage_snap);
            CloseHandle(hVol);
        }
    }

    // 3. Universal Fallback: ReFS (V: Dev Drive), FAT32/exFAT, Removable Drives, or Unprivileged Console!
    char stage_snap[540];
    snprintf(stage_snap, sizeof(stage_snap), "%s.build", snap_path);
    uint64_t cnt = 0;
    if (zrqs2_build_from_dirwalk(root, v->drive, stage_snap, &cnt)) {
        AcquireSRWLockExclusive(&v->rwlock);
        zrqs2_unmap_volume(v);
        MoveFileExA(stage_snap, snap_path, MOVEFILE_REPLACE_EXISTING);
        int mapped = zrqs2_map_snapshot(v, snap_path);
        ReleaseSRWLockExclusive(&v->rwlock);
        return mapped;
    }
    DeleteFileA(stage_snap);
    return 0;
}

static DWORD WINAPI load_volume_thread(LPVOID arg) {
    Zrqs2Volume* v = (Zrqs2Volume*)arg;
    if (load_or_rebuild_volume(v, 0)) {
        if (v->mode == ZRQS2_MODE_RAW_MFT && v->journal_id != 0) {
            v->h_watch_thread = CreateThread(NULL, 0, usn_watcher_thread, v, 0, NULL);
        } else {
            v->h_watch_thread = CreateThread(NULL, 0, rdc_watcher_thread, v, 0, NULL);
        }
    }
    return 0;
}

// Background monitor for removable/reconnected volumes (e.g., USB SSD or V: VHDX attach/detach)
static DWORD WINAPI volume_hotplug_thread(LPVOID arg) {
    (void)arg;
    if (!g_svc.auto_drives || g_svc.watch_dir_mode) return 0;
    while (WaitForSingleObject(g_stop_event, 5000) == WAIT_TIMEOUT) {
        DWORD mask = GetLogicalDrives();
        for (int i = 2; i < 26; ++i) { // C:..Z:
            char d = (char)('A' + i);
            int present = (mask & (1u << i)) != 0;
            char root[4] = { d, ':', '\\', '\0' };
            UINT dtype = present ? GetDriveTypeA(root) : DRIVE_NO_ROOT_DIR;
            int eligible = (dtype == DRIVE_FIXED || dtype == DRIVE_REMOVABLE);

            int existing = -1;
            LONG vc = InterlockedCompareExchange(&g_svc.vol_count, 0, 0);
            for (LONG k = 0; k < vc; ++k) if (g_svc.vols[k].drive == d) { existing = (int)k; break; }

            if (eligible && existing < 0 && vc < ZRQS2_MAX_VOLUMES) {
                AcquireSRWLockExclusive(&g_svc.vol_list_lock);
                LONG idx = g_svc.vol_count;
                if (idx < ZRQS2_MAX_VOLUMES) {
                    Zrqs2Volume* nv = &g_svc.vols[idx];
                    memset(nv, 0, sizeof(*nv));
                    nv->drive = d;
                    InitializeSRWLock(&nv->rwlock);
                    InterlockedIncrement(&g_svc.vol_count);
                    ReleaseSRWLockExclusive(&g_svc.vol_list_lock);
                    HANDLE th = CreateThread(NULL, 0, load_volume_thread, nv, 0, NULL);
                    if (th) CloseHandle(th);
                } else {
                    ReleaseSRWLockExclusive(&g_svc.vol_list_lock);
                }
            } else if (!eligible && existing >= 0 && g_svc.vols[existing].loaded) {
                // Volume detached -> cleanly mark offline & stop its watcher
                Zrqs2Volume* dv = &g_svc.vols[existing];
                dv->stop_watch = 1;
                if (dv->h_watch_thread) { WaitForSingleObject(dv->h_watch_thread, 1000); CloseHandle(dv->h_watch_thread); dv->h_watch_thread = NULL; }
                AcquireSRWLockExclusive(&dv->rwlock);
                zrqs2_unmap_volume(dv);
                ReleaseSRWLockExclusive(&dv->rwlock);
            } else if (eligible && existing >= 0 && !g_svc.vols[existing].loaded) {
                // Reconnected volume!
                Zrqs2Volume* rv = &g_svc.vols[existing];
                rv->stop_watch = 0;
                HANDLE th = CreateThread(NULL, 0, load_volume_thread, rv, 0, NULL);
                if (th) CloseHandle(th);
            }
        }
    }
    return 0;
}

// ============================================================================
// IPC Handlers: v1 Backward-Compat + v2 Binary + Shared Typed JSON Extension API
// ============================================================================

static int parse_exts_into_spec(const char* ext_ptr, size_t ext_len, Zrqs2QuerySpec* sp) {
    size_t s = 0;
    while (s < ext_len) {
        size_t e = s;
        while (e < ext_len && ext_ptr[e] != ';' && ext_ptr[e] != ',') e++;
        size_t el = e - s;
        if (el > 0 && ext_ptr[s] == '.') { s++; el--; }
        if(!el||el>=24||sp->n_exts>=8) return 0;
        if (el) {
            int idx = sp->n_exts++;
            for (size_t k = 0; k < el; ++k) sp->exts[idx][k] = (char)g_lo[(uint8_t)ext_ptr[s + k]];
            sp->exts[idx][el] = '\0';
            sp->ext_lens[idx] = el;
        }
        s = e + 1;
    }
    return 1;
}

static int parse_toks_into_spec(const char* toks_ptr, size_t toks_len, Zrqs2QuerySpec* sp) {
    size_t best = 0;
    size_t s = 0;
    while (s < toks_len) {
        size_t e = s;
        while (e < toks_len && toks_ptr[e] != '\t') e++;
        size_t tl = e - s;
        if(tl>=128||(tl&&sp->n_toks>=8)) return 0;
        if (tl) {
            int idx = sp->n_toks++;
            for (size_t k = 0; k < tl; ++k) sp->toks[idx][k] = g_lo[(uint8_t)toks_ptr[s + k]];
            sp->tok_lens[idx] = tl;
            sp->tok_masks[idx] = zrqs2_char_mask(sp->toks[idx], tl);
            if (tl > best) { best = tl; sp->primary_tok = idx; }
        }
        s = e + 1;
    }
    return 1;
}

static uint32_t handle_query_v1(const uint8_t* req, uint32_t req_len, uint8_t* resp, uint32_t resp_cap, HANDLE caller_tok) {
    if (req_len < 20) { resp[0] = ZRQ_ST_ERR; return 1; }
    if (!InterlockedCompareExchange(&g_svc.ready, 0, 0)) { resp[0] = ZRQ_ST_INDEXING; return 1; }

    uint16_t limit = zrq_get_u16(req + 4);
    uint16_t scope_len = zrq_get_u16(req + 6);
    uint16_t ext_len = zrq_get_u16(req + 8);
    uint16_t toks_len = zrq_get_u16(req + 10);
    if (20u + scope_len + ext_len + toks_len > req_len) { resp[0] = ZRQ_ST_ERR; return 1; }
    if (limit == 0 || limit > 128) limit = 25;

    Zrqs2QuerySpec sp;
    memset(&sp, 0, sizeof(sp));
    sp.drive_lo = g_lo[req[1]];
    sp.files_only = (req[2] & ZRQ_QFLAG_FILES_ONLY) ? 1 : 0;
    sp.dirs_only = (req[2] & ZRQ_QFLAG_DIRS_ONLY) ? 1 : 0;
    sp.boost_apps = (req[2] & ZRQ_QFLAG_BOOST_APPS) ? 1 : 0;
    sp.limit = limit;
    sp.min_size = zrq_get_u64(req + 12);
    sp.enforce_perms = 1;
    sp.caller_token = caller_tok;

    const char* scope_ptr = (const char*)(req + 20);
    const char* ext_ptr = scope_ptr + scope_len;
    const char* toks_ptr = ext_ptr + ext_len;
    if(scope_len>=sizeof(sp.scope)) { resp[0]=ZRQ_ST_ERR; return 1; }
    if (scope_len > 0 && scope_len < sizeof(sp.scope)) { memcpy(sp.scope, scope_ptr, scope_len); sp.scope[scope_len] = '\0'; }
    if(!parse_exts_into_spec(ext_ptr, ext_len, &sp)) { resp[0]=ZRQ_ST_ERR; return 1; }
    if(!parse_toks_into_spec(toks_ptr, toks_len, &sp)) { resp[0]=ZRQ_ST_ERR; return 1; }

    Zrqs2Hit* hits = (Zrqs2Hit*)malloc(limit * sizeof(Zrqs2Hit));
    if (!hits) { resp[0] = ZRQ_ST_ERR; return 1; }
    Zrqs2QueryStats st;
    LONG vc = InterlockedCompareExchange(&g_svc.vol_count, 0, 0);
    zrqs2_query_volumes(g_svc.vols, (int)vc, &sp, hits, limit, &st);
    if (st.auth_denied) { free(hits); resp[0] = ZRQ_ST_DENIED; return 1; }

    uint32_t out_pos = 29, written = 0;
    for (uint32_t i = 0; i < st.hit_count; ++i) {
        size_t plen = strlen(hits[i].path);
        if (out_pos + 19u + (uint32_t)plen > resp_cap) break;
        zrq_put_u64(resp + out_pos, hits[i].score);
        zrq_put_u64(resp + out_pos + 8, hits[i].size);
        resp[out_pos + 16] = hits[i].is_dir;
        zrq_put_u16(resp + out_pos + 17, (uint16_t)plen);
        memcpy(resp + out_pos + 19, hits[i].path, plen);
        out_pos += 19u + (uint32_t)plen;
        written++;
    }
    free(hits);

    resp[0] = ZRQ_ST_OK;
    zrq_put_u64(resp + 1, st.total_entries);
    zrq_put_u64(resp + 9, st.matched_total);
    zrq_put_u64(resp + 17, st.elapsed_us);
    zrq_put_u32(resp + 25, written);
    return out_pos;
}

// ZRQ_OP_QUERY_V2 (6):
// Req: [0]=6 [1]=drive [2]=qflags [3]=sort_mode [4..5]=limit [6..7]=offset [8..9]=scope_len
//      [10..11]=ext_len [12..13]=toks_len [14..15]=content_len [16..23]=min_size [24..31]=max_size
//      [32..35]=min_mtime [36..39]=max_mtime [40..]=scope + ext + toks + content
// Resp: [0]=ST [1..8]=total_entries [9..16]=matched_total [17..24]=elapsed_us [25..32]=denied_count
//       [33..36]=count, items: [score u64][size u64][mtime u32][is_dir u8][plen u16][slen u16][path][snippet]
static uint32_t handle_query_v2(const uint8_t* req, uint32_t req_len, uint8_t* resp, uint32_t resp_cap, HANDLE caller_tok) {
    if (req_len < 40) { resp[0] = ZRQ_ST_ERR; return 1; }
    if (!InterlockedCompareExchange(&g_svc.ready, 0, 0)) { resp[0] = ZRQ_ST_INDEXING; return 1; }

    uint16_t limit = zrq_get_u16(req + 4);
    uint16_t offset = zrq_get_u16(req + 6);
    uint16_t scope_len = zrq_get_u16(req + 8);
    uint16_t ext_len = zrq_get_u16(req + 10);
    uint16_t toks_len = zrq_get_u16(req + 12);
    uint16_t content_len = zrq_get_u16(req + 14);
    if (40u + scope_len + ext_len + toks_len + content_len > req_len) { resp[0] = ZRQ_ST_ERR; return 1; }
    if (limit == 0 || limit > 128) limit = 40;

    Zrqs2QuerySpec sp;
    memset(&sp, 0, sizeof(sp));
    sp.drive_lo = g_lo[req[1]];
    sp.files_only = (req[2] & ZRQ_QFLAG_FILES_ONLY) ? 1 : 0;
    sp.dirs_only = (req[2] & ZRQ_QFLAG_DIRS_ONLY) ? 1 : 0;
    sp.boost_apps = (req[2] & ZRQ_QFLAG_BOOST_APPS) ? 1 : 0;
    sp.sort_mode = req[3];
    sp.limit = limit;
    sp.offset = offset;
    SearchExclusions rules;
    if(req[2]&ZRQ_QFLAG_EXCLUSIONS) {
        size_t used=40u+scope_len+ext_len+toks_len+content_len;
        if(req_len<=used||req_len-used>32768) { resp[0]=ZRQ_ST_ERR;return 1; }
        parse_exclusions(&rules,(const char*)req+used,(int)(req_len-used));
        if(!rules.count) { resp[0]=ZRQ_ST_ERR;return 1; }
        sp.exclusions=&rules;
    }
    sp.min_size = zrq_get_u64(req + 16);
    sp.max_size = zrq_get_u64(req + 24);
    sp.min_mtime = zrq_get_u32(req + 32);
    sp.max_mtime = zrq_get_u32(req + 36);
    sp.enforce_perms = 1;
    sp.caller_token = caller_tok;

    if(scope_len>=sizeof(sp.scope)||content_len>=sizeof(sp.content_needle)) { resp[0]=ZRQ_ST_ERR;return 1; }
    const char* p = (const char*)(req + 40);
    if (scope_len > 0 && scope_len < sizeof(sp.scope)) { memcpy(sp.scope, p, scope_len); sp.scope[scope_len] = '\0'; }
    p += scope_len;
    if(!parse_exts_into_spec(p, ext_len, &sp)) { resp[0]=ZRQ_ST_ERR; return 1; } p += ext_len;
    if(!parse_toks_into_spec(p, toks_len, &sp)) { resp[0]=ZRQ_ST_ERR; return 1; } p += toks_len;
    if (content_len > 0 && content_len < sizeof(sp.content_needle)) {
        memcpy(sp.content_needle, p, content_len);
        sp.content_needle[content_len] = '\0';
        sp.content_len = content_len;
    }

    Zrqs2Hit* hits = (Zrqs2Hit*)malloc(limit * sizeof(Zrqs2Hit));
    if (!hits) { resp[0] = ZRQ_ST_ERR; return 1; }
    Zrqs2QueryStats st;
    LONG vc = InterlockedCompareExchange(&g_svc.vol_count, 0, 0);
    zrqs2_query_volumes(g_svc.vols, (int)vc, &sp, hits, limit, &st);
    if (st.auth_denied) { free(hits); resp[0] = ZRQ_ST_DENIED; return 1; }

    uint32_t out_pos = 37, written = 0;
    for (uint32_t i = 0; i < st.hit_count; ++i) {
        size_t plen = strlen(hits[i].path);
        size_t slen = strlen(hits[i].snippet);
        if (out_pos + 25u + (uint32_t)plen + (uint32_t)slen > resp_cap) break;
        zrq_put_u64(resp + out_pos, hits[i].score);
        zrq_put_u64(resp + out_pos + 8, hits[i].size);
        zrq_put_u32(resp + out_pos + 16, hits[i].mtime);
        resp[out_pos + 20] = hits[i].is_dir;
        zrq_put_u16(resp + out_pos + 21, (uint16_t)plen);
        zrq_put_u16(resp + out_pos + 23, (uint16_t)slen);
        memcpy(resp + out_pos + 25, hits[i].path, plen);
        if (slen > 0) memcpy(resp + out_pos + 25 + plen, hits[i].snippet, slen);
        out_pos += 25u + (uint32_t)plen + (uint32_t)slen;
        written++;
    }
    free(hits);

    resp[0] = ZRQ_ST_OK;
    zrq_put_u64(resp + 1, st.total_entries);
    zrq_put_u64(resp + 9, st.matched_total);
    zrq_put_u64(resp + 17, st.elapsed_us);
    zrq_put_u64(resp + 25, st.denied_count);
    zrq_put_u32(resp + 33, written);
    return out_pos;
}

static uint32_t handle_du(const uint8_t* req, uint32_t req_len, uint8_t* resp, uint32_t resp_cap, HANDLE caller_tok) {
    if (req_len < 6) { resp[0] = ZRQ_ST_ERR; return 1; }
    if (!InterlockedCompareExchange(&g_svc.ready, 0, 0)) { resp[0] = ZRQ_ST_INDEXING; return 1; }

    uint16_t limit = zrq_get_u16(req + 2);
    uint16_t path_len = zrq_get_u16(req + 4);
    if (6u + path_len > req_len) { resp[0] = ZRQ_ST_ERR; return 1; }
    if (limit == 0 || limit > 128) limit = 25;

    Zrqs2DuEntry* items = (Zrqs2DuEntry*)malloc(limit * sizeof(Zrqs2DuEntry));
    if (!items) { resp[0] = ZRQ_ST_ERR; return 1; }
    Zrqs2DuStats st;
    LONG vc = InterlockedCompareExchange(&g_svc.vol_count, 0, 0);
    int rc = zrqs2_du_volumes(g_svc.vols, (int)vc, (const char*)(req + 6), path_len, limit, caller_tok, 1, items, limit, &st);
    if (rc < 0) { free(items); resp[0] = ZRQ_ST_DENIED; return 1; }
    if (rc == 0) { free(items); resp[0] = ZRQ_ST_ERR; return 1; }

    uint32_t out_pos = 37, written = 0;
    for (uint32_t i = 0; i < st.item_count; ++i) {
        size_t plen = strlen(items[i].path);
        if (out_pos + 27u + (uint32_t)plen > resp_cap) break;
        zrq_put_u64(resp + out_pos, items[i].bytes);
        zrq_put_u64(resp + out_pos + 8, items[i].files);
        zrq_put_u64(resp + out_pos + 16, items[i].dirs);
        resp[out_pos + 24] = items[i].is_dir;
        zrq_put_u16(resp + out_pos + 25, (uint16_t)plen);
        memcpy(resp + out_pos + 27, items[i].path, plen);
        out_pos += 27u + (uint32_t)plen;
        written++;
    }
    free(items);

    resp[0] = ZRQ_ST_OK;
    zrq_put_u64(resp + 1, st.total_bytes);
    zrq_put_u64(resp + 9, st.total_files);
    zrq_put_u64(resp + 17, st.total_dirs);
    zrq_put_u64(resp + 25, st.elapsed_us);
    zrq_put_u32(resp + 33, written);
    return out_pos;
}

static uint32_t handle_preview(const uint8_t* req, uint32_t req_len, uint8_t* resp, uint32_t resp_cap, HANDLE caller_tok) {
    if (req_len < 4) { resp[0] = ZRQ_ST_ERR; return 1; }
    uint16_t plen = zrq_get_u16(req + 2);
    if (4u + plen > req_len || plen == 0 || plen >= 4096) { resp[0] = ZRQ_ST_ERR; return 1; }
    char path[4096];
    memcpy(path, req + 4, plen);
    path[plen] = '\0';

    uint64_t fsz = 0; uint32_t mtime = 0, attrs = 0; int is_bin = 0;
    char snippet[4096];
    if (!zrqs2_preview_file(path, caller_tok, 1, &fsz, &mtime, &attrs, &is_bin, snippet, sizeof(snippet))) {
        resp[0] = ZRQ_ST_DENIED;
        return 1;
    }
    size_t slen = strlen(snippet);
    if (20u + slen > resp_cap) slen = resp_cap - 20u;
    resp[0] = ZRQ_ST_OK;
    resp[1] = (uint8_t)(is_bin ? 1 : 0);
    zrq_put_u64(resp + 2, fsz);
    zrq_put_u32(resp + 10, mtime);
    zrq_put_u32(resp + 14, attrs);
    zrq_put_u16(resp + 18, (uint16_t)slen);
    if (slen > 0) memcpy(resp + 20, snippet, slen);
    return (uint32_t)(20u + slen);
}

static uint32_t handle_status_v1(uint8_t* resp, uint32_t resp_cap) {
    if (resp_cap < 80) { resp[0] = ZRQ_ST_ERR; return 1; }
    uint64_t tot_f = 0, tot_d = 0, tot_b = 0, tot_priv = 0, tot_upd = 0;
    uint8_t ready = (uint8_t)InterlockedCompareExchange(&g_svc.ready, 0, 0);
    LONG vc = InterlockedCompareExchange(&g_svc.vol_count, 0, 0);

    uint32_t out_pos = 67;
    uint8_t vcnt = 0;
    for (LONG i = 0; i < vc; ++i) {
        Zrqs2Volume* v = &g_svc.vols[i];
        if (!v->loaded) continue;
        AcquireSRWLockShared(&v->rwlock);
        uint64_t vf = v->files_count, vd = v->dirs_count, vb = v->total_bytes, vu = v->live_updates;
        uint64_t vp = zrqs2_volume_private_bytes(v);
        ReleaseSRWLockShared(&v->rwlock);
        tot_f += vf; tot_d += vd; tot_b += vb; tot_priv += vp; tot_upd += vu;
        if (out_pos + 26u <= resp_cap) {
            resp[out_pos] = (uint8_t)v->drive;
            resp[out_pos + 1] = (v->mode == ZRQS2_MODE_RAW_MFT) ? 1 : 0;
            zrq_put_u64(resp + out_pos + 2, vf + vd);
            zrq_put_u64(resp + out_pos + 10, vb);
            zrq_put_u64(resp + out_pos + 18, vu);
            out_pos += 26u;
            vcnt++;
        }
    }

    resp[0] = ready ? ZRQ_ST_OK : ZRQ_ST_INDEXING;
    zrq_put_u64(resp + 1, (GetTickCount64() - g_svc.start_tick) / 1000ULL);
    zrq_put_u64(resp + 9, tot_f + tot_d);
    zrq_put_u64(resp + 17, tot_f);
    zrq_put_u64(resp + 25, tot_d);
    zrq_put_u64(resp + 33, tot_b);
    zrq_put_u64(resp + 41, tot_priv);
    zrq_put_u64(resp + 49, tot_upd);
    zrq_put_u64(resp + 57, g_svc.scan_ms);
    resp[65] = ready;
    resp[66] = vcnt;
    return out_pos;
}

static size_t json_esc(const char* src, char* dst, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 6 < cap; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') { dst[j++] = '\\'; dst[j++] = (char)c; }
        else if (c == '\n') { dst[j++] = '\\'; dst[j++] = 'n'; }
        else if (c == '\r') { dst[j++] = '\\'; dst[j++] = 'r'; }
        else if (c == '\t') { dst[j++] = '\\'; dst[j++] = 't'; }
        else if (c < 32) { j += (size_t)snprintf(dst + j, cap - j, "\\u%04x", c); }
        else dst[j++] = (char)c;
    }
    dst[j] = '\0';
    return j;
}

static uint32_t handle_status_v2_json(uint8_t* resp, uint32_t resp_cap) {
    PROCESS_MEMORY_COUNTERS_EX pmc;
    memset(&pmc, 0, sizeof(pmc));
    pmc.cb = sizeof(pmc);
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc));

    uint64_t tot_f = 0, tot_d = 0, tot_b = 0, tot_priv = 0, tot_map = 0, tot_uniq = 0, tot_upd = 0;
    uint8_t ready = (uint8_t)InterlockedCompareExchange(&g_svc.ready, 0, 0);
    LONG vc = InterlockedCompareExchange(&g_svc.vol_count, 0, 0);

    char* out = (char*)(resp + 1);
    size_t cap = resp_cap - 2;
    size_t pos = 0;

    char vols_json[16384];
    size_t vpos = 0;
    vols_json[vpos++] = '[';
    int first = 1;
    for (LONG i = 0; i < vc; ++i) {
        Zrqs2Volume* v = &g_svc.vols[i];
        if (!v->loaded) continue;
        AcquireSRWLockShared(&v->rwlock);
        uint64_t vf = v->files_count, vd = v->dirs_count, vb = v->total_bytes, vu = v->live_updates;
        uint64_t vp = zrqs2_volume_private_bytes(v);
        uint64_t vm = zrqs2_volume_mapped_bytes(v);
        uint64_t uniq = v->base.hdr ? v->base.hdr->unique_names : 0;
        uint64_t comp = v->compactions, roll = v->rollovers;
        const char* mstr = (v->mode == ZRQS2_MODE_RAW_MFT) ? "raw-MFT" : ((v->mode == ZRQS2_MODE_USN_ENUM) ? "USN-enum" : "dir-walk");
        ReleaseSRWLockShared(&v->rwlock);
        tot_f += vf; tot_d += vd; tot_b += vb; tot_priv += vp; tot_map += vm; tot_uniq += uniq; tot_upd += vu;
        if (!first && vpos + 2 < sizeof(vols_json)) vols_json[vpos++] = ',';
        first = 0;
        vpos += (size_t)snprintf(vols_json + vpos, sizeof(vols_json) - vpos,
            "{\"drive\":\"%c:\",\"fs\":\"%s\",\"mode\":\"%s\",\"entries\":%llu,\"unique_names\":%llu,\"bytes\":%llu,\"private_bytes\":%llu,\"mapped_bytes\":%llu,\"live_updates\":%llu,\"compactions\":%llu,\"rollovers\":%llu}",
            v->drive, g_svc.fs_names[i][0] ? g_svc.fs_names[i] : "NTFS", mstr,
            (unsigned long long)(vf + vd), (unsigned long long)uniq, (unsigned long long)vb,
            (unsigned long long)vp, (unsigned long long)vm, (unsigned long long)vu,
            (unsigned long long)comp, (unsigned long long)roll);
    }
    if (vpos + 2 < sizeof(vols_json)) { vols_json[vpos++] = ']'; vols_json[vpos] = '\0'; }

    pos = (size_t)snprintf(out, cap,
        "{\"api\":\"zrq.search/v2\",\"version\":\"%s\",\"ready\":%s,\"auth_mode\":\"%s\",\"snapshot_acl_mode\":\"%s\",\"permission_enforced\":true,\"external_egress\":false,\"max_pipe_instances\":%u,\"worker_pool_size\":%u,\"active_workers\":%ld,\"rejected_clients\":%lld,\"timed_out_clients\":%lld,\"auth_rejected\":%lld,\"uptime_sec\":%llu,\"scan_ms\":%llu,\"total_entries\":%llu,\"total_files\":%llu,\"total_dirs\":%llu,\"unique_names\":%llu,\"total_bytes\":%llu,\"index_private_bytes\":%llu,\"index_mapped_bytes\":%llu,\"proc_private_bytes\":%llu,\"proc_ws_bytes\":%llu,\"live_updates\":%llu,\"volumes\":%s}",
        SVC_VERSION_STR, ready ? "true" : "false",
        g_svc.elevated_mode ? "elevated-fail-closed" : "standalone-unprivileged",
        g_svc.elevated_mode ? "system-admin-only" : "owner-only",
        ZRQ_MAX_PIPE_INSTANCES, ZRQ_WORKER_POOL_SIZE,
        (long)InterlockedCompareExchange(&g_svc.active_workers, 0, 0),
        (long long)InterlockedCompareExchange64(&g_svc.rejected_clients, 0, 0),
        (long long)InterlockedCompareExchange64(&g_svc.timed_out_clients, 0, 0),
        (long long)InterlockedCompareExchange64(&g_svc.auth_rejected, 0, 0),
        (unsigned long long)((GetTickCount64() - g_svc.start_tick) / 1000ULL),
        (unsigned long long)g_svc.scan_ms,
        (unsigned long long)(tot_f + tot_d), (unsigned long long)tot_f, (unsigned long long)tot_d,
        (unsigned long long)tot_uniq, (unsigned long long)tot_b,
        (unsigned long long)tot_priv, (unsigned long long)tot_map,
        (unsigned long long)pmc.PrivateUsage, (unsigned long long)pmc.WorkingSetSize,
        (unsigned long long)tot_upd, vols_json);

    resp[0] = ZRQ_ST_OK;
    return (uint32_t)(1 + pos);
}

// Minimal safe JSON field extractor for ZRQ_OP_JSON_API (9) — read-only extension API!
static int json_get_str(const char* js, const char* key, char* out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char* p = strstr(js, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p != '"') return 0;
    p++;
    size_t j = 0;
    while (*p && *p != '"' && j + 1 < cap) {
        if (*p == '\\' && p[1]) { p++; }
        out[j++] = *p++;
    }
    out[j] = '\0';
    return 1;
}

static uint64_t json_get_u64(const char* js, const char* key, uint64_t def) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char* p = strstr(js, pat);
    if (!p) return def;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p < '0' || *p > '9') return def;
    return _strtoui64(p, NULL, 10);
}

static uint32_t handle_json_api(const uint8_t* req, uint32_t req_len, uint8_t* resp, uint32_t resp_cap, HANDLE caller_tok) {
    if (req_len < 2) { resp[0] = ZRQ_ST_ERR; return 1; }
    char js[ZRQ_MAX_REQ_BYTES];
    size_t jlen = req_len - 1;
    if (jlen >= sizeof(js)) jlen = sizeof(js) - 1;
    memcpy(js, req + 1, jlen);
    js[jlen] = '\0';

    char op[32] = "";
    json_get_str(js, "op", op, sizeof(op));

    if (strcmp(op, "capabilities") == 0) {
        const char* body = "{\"api\":\"zrq.search/v2\",\"version\":\"2.0.1\",\"readonly\":true,\"permission_enforced\":true,\"fail_closed\":true,\"external_egress\":false,\"ops\":[\"capabilities\",\"status\",\"query\",\"du\",\"preview\"],\"sorts\":[\"relevance\",\"size\",\"date\",\"name\",\"path\"],\"filters\":[\"drive\",\"ext\",\"scope\",\"files_only\",\"dirs_only\",\"min_size\",\"max_size\",\"min_mtime\",\"content\"]}";
        resp[0] = ZRQ_ST_OK;
        size_t n = strlen(body);
        memcpy(resp + 1, body, n);
        return (uint32_t)(1 + n);
    }
    if (strcmp(op, "status") == 0) {
        return handle_status_v2_json(resp, resp_cap);
    }
    if (strcmp(op, "du") == 0) {
        char path[1024] = "";
        json_get_str(js, "path", path, sizeof(path));
        uint32_t lim = (uint32_t)json_get_u64(js, "limit", 25);
        if (lim == 0 || lim > 128) lim = 25;
        Zrqs2DuEntry* items = (Zrqs2DuEntry*)malloc(lim * sizeof(Zrqs2DuEntry));
        if (!items) { resp[0] = ZRQ_ST_ERR; return 1; }
        Zrqs2DuStats dst;
        LONG vc = InterlockedCompareExchange(&g_svc.vol_count, 0, 0);
        int rc = zrqs2_du_volumes(g_svc.vols, (int)vc, path, strlen(path), lim, caller_tok, 1, items, lim, &dst);
        if (rc < 0) {
            free(items);
            const char* e = "{\"ok\":false,\"error\":\"access_denied\"}";
            resp[0] = ZRQ_ST_DENIED; memcpy(resp + 1, e, strlen(e)); return (uint32_t)(1 + strlen(e));
        }
        if (rc == 0) {
            free(items);
            const char* e = "{\"ok\":false,\"error\":\"not_found\"}";
            resp[0] = ZRQ_ST_ERR; memcpy(resp + 1, e, strlen(e)); return (uint32_t)(1 + strlen(e));
        }
        char* out = (char*)(resp + 1);
        size_t cap = resp_cap - 2;
        size_t pos = (size_t)snprintf(out, cap,
            "{\"ok\":true,\"api\":\"zrq.search/v2\",\"total_bytes\":%llu,\"total_files\":%llu,\"total_dirs\":%llu,\"elapsed_us\":%llu,\"items\":[",
            (unsigned long long)dst.total_bytes, (unsigned long long)dst.total_files,
            (unsigned long long)dst.total_dirs, (unsigned long long)dst.elapsed_us);
        char ep[2048];
        for (uint32_t i = 0; i < dst.item_count && pos + 256 < cap; ++i) {
            json_esc(items[i].path, ep, sizeof(ep));
            pos += (size_t)snprintf(out + pos, cap - pos,
                "%s{\"bytes\":%llu,\"files\":%llu,\"dirs\":%llu,\"is_dir\":%s,\"path\":\"%s\"}",
                i ? "," : "", (unsigned long long)items[i].bytes, (unsigned long long)items[i].files,
                (unsigned long long)items[i].dirs, items[i].is_dir ? "true" : "false", ep);
        }
        pos += (size_t)snprintf(out + pos, cap - pos, "]}");
        free(items);
        resp[0] = ZRQ_ST_OK;
        return (uint32_t)(1 + pos);
    }
    if (strcmp(op, "preview") == 0) {
        char path[1024] = "";
        if (!json_get_str(js, "path", path, sizeof(path)) || !path[0]) {
            const char* e = "{\"ok\":false,\"error\":\"missing path\"}";
            resp[0] = ZRQ_ST_ERR; memcpy(resp + 1, e, strlen(e)); return (uint32_t)(1 + strlen(e));
        }
        uint64_t fsz = 0; uint32_t mt = 0, attrs = 0; int is_bin = 0;
        char snip[2048], esc_p[2048], esc_s[4096];
        if (!zrqs2_preview_file(path, caller_tok, 1, &fsz, &mt, &attrs, &is_bin, snip, sizeof(snip))) {
            const char* e = "{\"ok\":false,\"error\":\"access_denied_or_not_found\"}";
            resp[0] = ZRQ_ST_DENIED; memcpy(resp + 1, e, strlen(e)); return (uint32_t)(1 + strlen(e));
        }
        json_esc(path, esc_p, sizeof(esc_p));
        json_esc(snip, esc_s, sizeof(esc_s));
        size_t n = (size_t)snprintf((char*)(resp + 1), resp_cap - 2,
            "{\"ok\":true,\"path\":\"%s\",\"size\":%llu,\"mtime\":%u,\"attrs\":%u,\"is_binary\":%s,\"snippet\":\"%s\"}",
            esc_p, (unsigned long long)fsz, mt, attrs, is_bin ? "true" : "false", esc_s);
        resp[0] = ZRQ_ST_OK;
        return (uint32_t)(1 + n);
    }
    if (strcmp(op, "query") == 0) {
        Zrqs2QuerySpec sp;
        memset(&sp, 0, sizeof(sp));
        char drv[8] = "", ext[256] = "", qstr[1026] = "", sort_s[24] = "", cont[129] = "";
        if (json_get_str(js, "drive", drv, sizeof(drv)) && drv[0]) sp.drive_lo = g_lo[(uint8_t)drv[0]];
        json_get_str(js, "scope", sp.scope, sizeof(sp.scope));
        if (json_get_str(js, "ext", ext, sizeof(ext))) if(!parse_exts_into_spec(ext, strlen(ext), &sp)) { resp[0]=ZRQ_ST_ERR; return 1; }
        if (json_get_str(js, "q", qstr, sizeof(qstr))) {
            for (char* c = qstr; *c; ++c) if (*c == ' ') *c = '\t';
            if(!parse_toks_into_spec(qstr, strlen(qstr), &sp)) { resp[0]=ZRQ_ST_ERR; return 1; }
        }
        if (json_get_str(js, "content", cont, sizeof(cont)) && cont[0]) {
            if(strlen(cont)>=sizeof(sp.content_needle)) { resp[0]=ZRQ_ST_ERR;return 1; }
            snprintf(sp.content_needle, sizeof(sp.content_needle), "%s", cont);
            sp.content_len = strlen(sp.content_needle);
        }
        if (json_get_str(js, "sort", sort_s, sizeof(sort_s))) {
            if (_stricmp(sort_s, "size") == 0) sp.sort_mode = ZRQ_SORT_SIZE_DESC;
            else if (_stricmp(sort_s, "date") == 0 || _stricmp(sort_s, "modified") == 0) sp.sort_mode = ZRQ_SORT_DATE_DESC;
            else if (_stricmp(sort_s, "name") == 0) sp.sort_mode = ZRQ_SORT_NAME_ASC;
            else if (_stricmp(sort_s, "path") == 0) sp.sort_mode = ZRQ_SORT_PATH_ASC;
        }
        sp.limit = (uint32_t)json_get_u64(js, "limit", 25);
        if (sp.limit == 0 || sp.limit > 128) sp.limit = 25;
        sp.offset = (uint32_t)json_get_u64(js, "offset", 0);
        sp.min_size = json_get_u64(js, "min_size", 0);
        sp.max_size = json_get_u64(js, "max_size", 0);
        sp.min_mtime = (uint32_t)json_get_u64(js, "min_mtime", 0);
        sp.files_only = (strstr(js, "\"files_only\":true") != NULL) ? 1 : 0;
        sp.dirs_only = (strstr(js, "\"dirs_only\":true") != NULL) ? 1 : 0;
        sp.enforce_perms = 1;
        sp.caller_token = caller_tok;

        Zrqs2Hit* hits = (Zrqs2Hit*)malloc(sp.limit * sizeof(Zrqs2Hit));
        if (!hits) { resp[0] = ZRQ_ST_ERR; return 1; }
        Zrqs2QueryStats st;
        LONG vc = InterlockedCompareExchange(&g_svc.vol_count, 0, 0);
        zrqs2_query_volumes(g_svc.vols, (int)vc, &sp, hits, sp.limit, &st);
        if (st.auth_denied) {
            free(hits);
            const char* e = "{\"ok\":false,\"error\":\"caller_auth_required\"}";
            resp[0] = ZRQ_ST_DENIED; memcpy(resp + 1, e, strlen(e)); return (uint32_t)(1 + strlen(e));
        }

        char* out = (char*)(resp + 1);
        size_t cap = resp_cap - 2;
        size_t pos = (size_t)snprintf(out, cap,
            "{\"ok\":true,\"api\":\"zrq.search/v2\",\"index_entries\":%llu,\"matched_total\":%llu,\"denied_count\":%llu,\"elapsed_us\":%llu,\"hits\":[",
            (unsigned long long)st.total_entries, (unsigned long long)st.matched_total,
            (unsigned long long)st.denied_count, (unsigned long long)st.elapsed_us);
        char ep[2048], es[512];
        for (uint32_t i = 0; i < st.hit_count && pos + 256 < cap; ++i) {
            json_esc(hits[i].path, ep, sizeof(ep));
            json_esc(hits[i].snippet, es, sizeof(es));
            pos += (size_t)snprintf(out + pos, cap - pos,
                "%s{\"score\":%llu,\"size\":%llu,\"mtime\":%u,\"is_dir\":%s,\"path\":\"%s\",\"snippet\":\"%s\"}",
                i ? "," : "", (unsigned long long)hits[i].score, (unsigned long long)hits[i].size,
                hits[i].mtime, hits[i].is_dir ? "true" : "false", ep, es);
        }
        pos += (size_t)snprintf(out + pos, cap - pos, "]}");
        free(hits);
        resp[0] = ZRQ_ST_OK;
        return (uint32_t)(1 + pos);
    }

    const char* e = "{\"ok\":false,\"error\":\"unsupported_op\"}";
    resp[0] = ZRQ_ST_ERR; memcpy(resp + 1, e, strlen(e));
    return (uint32_t)(1 + strlen(e));
}

static void serve_client_pipe(HANDLE hp, HANDLE io_ev, uint8_t* frame_buf) {
    uint8_t* resp = frame_buf + 4;
    uint8_t hdr[4];
    int timed_out = 0;
    if (!pipe_read_exact_deadline(hp, io_ev, hdr, 4, g_svc.read_timeout_ms, &timed_out)) {
        if (timed_out) InterlockedIncrement64(&g_svc.timed_out_clients);
        return;
    }
    uint32_t rlen = zrq_get_u32(hdr);
    if (rlen == 0 || rlen > ZRQ_MAX_QUERY_BYTES) return;
    uint8_t req[ZRQ_MAX_QUERY_BYTES];
    if (!pipe_read_exact_deadline(hp, io_ev, req, rlen, g_svc.read_timeout_ms, &timed_out)) {
        if (timed_out) InterlockedIncrement64(&g_svc.timed_out_clients);
        return;
    }

    if(rlen>ZRQ_MAX_REQ_BYTES&&req[0]!=ZRQ_OP_QUERY_V2) return;
    // STRICTLY FAIL-CLOSED caller token capture: NEVER proceed with NULL, Anonymous, or Identification tokens!
    HANDLE caller_tok = NULL;
    int token_ok = 0;
    if (ImpersonateNamedPipeClient(hp)) {
        HANDLE raw_tok = NULL;
        if (OpenThreadToken(GetCurrentThread(), TOKEN_IMPERSONATE | TOKEN_QUERY | TOKEN_DUPLICATE, TRUE, &raw_tok)) {
            if (DuplicateTokenEx(raw_tok, TOKEN_IMPERSONATE | TOKEN_QUERY, NULL, SecurityImpersonation, TokenImpersonation, &caller_tok)) {
                token_ok = zrqs2_token_is_usable_impersonation(caller_tok);
            }
            CloseHandle(raw_tok);
        }
        RevertToSelf();
    }

    uint32_t resp_len = 0;
    if (!token_ok) {
        if (caller_tok) CloseHandle(caller_tok);
        InterlockedIncrement64(&g_svc.auth_rejected);
        if (req[0] == ZRQ_OP_JSON_API) {
            const char* e = "{\"ok\":false,\"error\":\"caller_impersonation_required\"}";
            resp[0] = ZRQ_ST_DENIED;
            memcpy(resp + 1, e, strlen(e));
            resp_len = (uint32_t)(1 + strlen(e));
        } else {
            resp[0] = ZRQ_ST_DENIED;
            resp_len = 1;
        }
    } else {
        switch (req[0]) {
            case ZRQ_OP_QUERY:     resp_len = handle_query_v1(req, rlen, resp, ZRQ_MAX_RESP_BYTES, caller_tok); break;
            case ZRQ_OP_QUERY_V2:  resp_len = handle_query_v2(req, rlen, resp, ZRQ_MAX_RESP_BYTES, caller_tok); break;
            case ZRQ_OP_DU:        resp_len = handle_du(req, rlen, resp, ZRQ_MAX_RESP_BYTES, caller_tok); break;
            case ZRQ_OP_PREVIEW:   resp_len = handle_preview(req, rlen, resp, ZRQ_MAX_RESP_BYTES, caller_tok); break;
            case ZRQ_OP_STATUS:    resp_len = handle_status_v1(resp, ZRQ_MAX_RESP_BYTES); break;
            case ZRQ_OP_STATUS_V2: resp_len = handle_status_v2_json(resp, ZRQ_MAX_RESP_BYTES); break;
            case ZRQ_OP_JSON_API:  resp_len = handle_json_api(req, rlen, resp, ZRQ_MAX_RESP_BYTES, caller_tok); break;
            default:               resp[0] = ZRQ_ST_ERR; resp_len = 1; break;
        }
        CloseHandle(caller_tok);
    }

    if (resp_len == 0 || resp_len > ZRQ_MAX_RESP_BYTES) {
        resp[0] = ZRQ_ST_ERR;
        resp_len = 1;
    }
    // Single atomic frame write ([4B len][payload]) + bounded EOF-drain wait (prevents DisconnectNamedPipe
    // dropping unread bytes while NEVER blocking indefinitely like synchronous FlushFileBuffers!)
    zrq_put_u32(frame_buf, resp_len);
    int wr_to = 0;
    if (!pipe_write_exact_deadline(hp, io_ev, frame_buf, 4u + resp_len, g_svc.write_timeout_ms, &wr_to)) {
        if (wr_to) InterlockedIncrement64(&g_svc.timed_out_clients);
        return;
    }
    // Wait briefly (up to 500ms) for client to finish reading and close pipe (completes in ~0.05ms normally!)
    uint8_t eof_b = 0;
    int drain_to = 0;
    pipe_read_exact_deadline(hp, io_ev, &eof_b, 1, 500, &drain_to);
}

static DWORD WINAPI worker_pool_thread(LPVOID arg) {
    (void)arg;
    HANDLE io_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    uint8_t* resp = (uint8_t*)malloc(ZRQ_MAX_RESP_BYTES + 4u);
    if (!io_ev || !resp) {
        if (io_ev) CloseHandle(io_ev);
        free(resp);
        return 0;
    }
    while (1) {
        HANDLE hp = INVALID_HANDLE_VALUE;
        EnterCriticalSection(&g_svc.q_lock);
        while (g_svc.q_count == 0 && !g_svc.q_stopping) {
            SleepConditionVariableCS(&g_svc.q_cv, &g_svc.q_lock, 500);
        }
        if (g_svc.q_count > 0) {
            hp = g_svc.q_handles[g_svc.q_head];
            g_svc.q_head = (g_svc.q_head + 1u) % ZRQ_CLIENT_QUEUE_CAP;
            g_svc.q_count--;
        } else if (g_svc.q_stopping) {
            LeaveCriticalSection(&g_svc.q_lock);
            break;
        }
        LeaveCriticalSection(&g_svc.q_lock);

        if (hp != INVALID_HANDLE_VALUE) {
            InterlockedIncrement(&g_svc.active_workers);
            serve_client_pipe(hp, io_ev, resp);
            DisconnectNamedPipe(hp);
            CloseHandle(hp);
            InterlockedDecrement(&g_svc.active_workers);
        }
    }
    free(resp);
    CloseHandle(io_ev);
    return 0;
}

static DWORD WINAPI initial_load_coordinator(LPVOID arg) {
    (void)arg;
    uint64_t t0 = GetTickCount64();
    HANDLE threads[ZRQS2_MAX_VOLUMES];
    LONG vc = InterlockedCompareExchange(&g_svc.vol_count, 0, 0);
    for (LONG i = 0; i < vc; ++i) {
        threads[i] = CreateThread(NULL, 0, load_volume_thread, &g_svc.vols[i], 0, NULL);
    }
    if (vc > 0) {
        WaitForMultipleObjects((DWORD)vc, threads, TRUE, INFINITE);
        for (LONG i = 0; i < vc; ++i) if (threads[i]) CloseHandle(threads[i]);
    }
    g_svc.scan_ms = GetTickCount64() - t0;
    InterlockedExchange(&g_svc.ready, 1);
    // Soft-trim temporary MFT staging heap pages once cold index is mapped!
    EmptyWorkingSet(GetCurrentProcess());
    return 0;
}

static int run_engine_v2(
    int as_service,
    const char* drives_csv, size_t drives_len,
    const char* sid, size_t sid_len,
    const char* pipe_name, size_t pipe_len,
    const char* cache_dir, size_t cache_len,
    const char* watch_dir, size_t watch_len,
    uint32_t flags,
    uint32_t io_timeout_ms
) {
    harden_dll_search();
    init_lo();
    zrqs2_init_tables();
    memset(&g_svc, 0, sizeof(g_svc));
    g_svc.start_tick = GetTickCount64();
    InitializeSRWLock(&g_svc.vol_list_lock);
    InitializeCriticalSection(&g_svc.q_lock);
    InitializeConditionVariable(&g_svc.q_cv);

    int proc_elevated = is_process_elevated_or_system();
    int want_standalone = (flags & ZRQ_SVC_FLAG_STANDALONE) != 0;
    if ((as_service || proc_elevated) && want_standalone) {
        fprintf(stderr, "zrq-find-svc: refusing --standalone-unprivileged in elevated/service context\n");
        DeleteCriticalSection(&g_svc.q_lock);
        return -10;
    }
    if (!as_service && !proc_elevated && !want_standalone) {
        fprintf(stderr, "zrq-find-svc: non-elevated console mode requires explicit --standalone-unprivileged flag\n");
        DeleteCriticalSection(&g_svc.q_lock);
        return -12;
    }

    g_svc.elevated_mode = (as_service || proc_elevated) ? 1 : 0;
    g_svc.standalone_unpriv = (!g_svc.elevated_mode && want_standalone) ? 1 : 0;
    g_svc.read_timeout_ms = (io_timeout_ms >= 250 && io_timeout_ms <= 10000) ? io_timeout_ms : ZRQ_DEFAULT_READ_MS;
    g_svc.write_timeout_ms = (g_svc.read_timeout_ms * 2u > ZRQ_DEFAULT_WRITE_MS) ? g_svc.read_timeout_ms * 2u : ZRQ_DEFAULT_WRITE_MS;

    get_current_user_sid_str(g_svc.owner_sid, sizeof(g_svc.owner_sid));
    if (sid && sid_len > 0 && sid_len < sizeof(g_svc.user_sid)) { memcpy(g_svc.user_sid, sid, sid_len); g_svc.user_sid[sid_len] = '\0'; }
    if (pipe_name && pipe_len > 0 && pipe_len < sizeof(g_svc.pipe_name)) { memcpy(g_svc.pipe_name, pipe_name, pipe_len); g_svc.pipe_name[pipe_len] = '\0'; }
    else snprintf(g_svc.pipe_name, sizeof(g_svc.pipe_name), "%s", ZRQ_DEFAULT_PIPE_NAME);

    if (cache_dir && cache_len > 0 && cache_len < sizeof(g_svc.cache_dir)) {
        memcpy(g_svc.cache_dir, cache_dir, cache_len); g_svc.cache_dir[cache_len] = '\0';
    } else if (g_svc.elevated_mode) {
        snprintf(g_svc.cache_dir, sizeof(g_svc.cache_dir), "C:\\ProgramData\\ZeroRequiem\\find");
    } else {
        char loc[384] = ".";
        GetEnvironmentVariableA("LOCALAPPDATA", loc, sizeof(loc));
        snprintf(g_svc.cache_dir, sizeof(g_svc.cache_dir), "%s\\ZeroRequiem\\find-v2-cache", loc);
    }

    // Enforce Protected DACL on cache directory and all future ZRQS2 snapshots BEFORE any I/O!
    const char* snap_owner = g_svc.elevated_mode ? NULL : g_svc.owner_sid;
    zrqs2_set_snapshot_security(g_svc.elevated_mode, snap_owner);
    if (!zrqs2_ensure_secure_dir(g_svc.cache_dir, g_svc.elevated_mode, snap_owner)) {
        fprintf(stderr, "zrq-find-svc: failed to lock snapshot directory ACL: %s\n", g_svc.cache_dir);
        DeleteCriticalSection(&g_svc.q_lock);
        return -11;
    }

    if (watch_dir && watch_len > 0 && watch_len < sizeof(g_svc.watch_dir)) {
        memcpy(g_svc.watch_dir, watch_dir, watch_len); g_svc.watch_dir[watch_len] = '\0';
        g_svc.watch_dir_mode = 1;
        Zrqs2Volume* v = &g_svc.vols[0];
        v->drive = (g_svc.watch_dir[0] >= 'a' && g_svc.watch_dir[0] <= 'z') ? (char)(g_svc.watch_dir[0] - 32) : g_svc.watch_dir[0];
        snprintf(v->root_prefix, sizeof(v->root_prefix), "%s", g_svc.watch_dir);
        InitializeSRWLock(&v->rwlock);
        g_svc.vol_count = 1;
    } else if (drives_len == 4 && _strnicmp(drives_csv, "AUTO", 4) == 0) {
        g_svc.auto_drives = 1;
        DWORD mask = GetLogicalDrives();
        for (int i = 2; i < 26 && g_svc.vol_count < ZRQS2_MAX_VOLUMES; ++i) {
            if ((mask & (1u << i)) == 0) continue;
            char d = (char)('A' + i);
            char root[4] = { d, ':', '\\', '\0' };
            UINT dt = GetDriveTypeA(root);
            if (dt == DRIVE_FIXED || dt == DRIVE_REMOVABLE) {
                Zrqs2Volume* v = &g_svc.vols[g_svc.vol_count++];
                v->drive = d;
                InitializeSRWLock(&v->rwlock);
            }
        }
    } else {
        for (size_t i = 0; i < drives_len && g_svc.vol_count < ZRQS2_MAX_VOLUMES; ++i) {
            char c = drives_csv[i];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
                char up = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
                int dup = 0;
                for (LONG k = 0; k < g_svc.vol_count; ++k) if (g_svc.vols[k].drive == up) dup = 1;
                if (!dup) {
                    Zrqs2Volume* v = &g_svc.vols[g_svc.vol_count++];
                    v->drive = up;
                    InitializeSRWLock(&v->rwlock);
                }
            }
        }
    }

    g_stop_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE workers[ZRQ_WORKER_POOL_SIZE];
    for (uint32_t wi = 0; wi < ZRQ_WORKER_POOL_SIZE; ++wi) {
        workers[wi] = CreateThread(NULL, 0, worker_pool_thread, NULL, 0, NULL);
    }
    HANDLE hLoader = CreateThread(NULL, 0, initial_load_coordinator, NULL, 0, NULL);
    HANDLE hHotplug = CreateThread(NULL, 0, volume_hotplug_thread, NULL, 0, NULL);

    // Lock pipe DACL strictly to SY, BA, and installing/owning user SID (NEVER broad AU if owner SID known!)
    char sddl[256];
    const char* allowed_sid = g_svc.user_sid[0] ? g_svc.user_sid : (g_svc.owner_sid[0] ? g_svc.owner_sid : NULL);
    if (allowed_sid) snprintf(sddl, sizeof(sddl), "D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;%s)", allowed_sid);
    else snprintf(sddl, sizeof(sddl), "D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    SECURITY_ATTRIBUTES sa; memset(&sa, 0, sizeof(sa)); sa.nLength = sizeof(sa);
    PSECURITY_DESCRIPTOR psd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl, SDDL_REVISION_1, &psd, NULL)) {
        SetEvent(g_stop_event);
        EnterCriticalSection(&g_svc.q_lock); g_svc.q_stopping = 1; LeaveCriticalSection(&g_svc.q_lock);
        WakeAllConditionVariable(&g_svc.q_cv);
        for (uint32_t wi = 0; wi < ZRQ_WORKER_POOL_SIZE; ++wi) if (workers[wi]) { WaitForSingleObject(workers[wi], 2000); CloseHandle(workers[wi]); }
        if (hLoader) { WaitForSingleObject(hLoader, 5000); CloseHandle(hLoader); }
        if (hHotplug) { WaitForSingleObject(hHotplug, 2000); CloseHandle(hHotplug); }
        CloseHandle(g_stop_event);
        DeleteCriticalSection(&g_svc.q_lock);
        return -13;
    }
    sa.lpSecurityDescriptor = psd;

    // Maintain up to ZRQ_MAX_PIPE_INSTANCES (8) bounded overlapped listening/active pipe handles!
    // Pre-arming 4 listeners avoids microsecond ERROR_PIPE_BUSY gaps while OS strictly caps total instances at 8.
    enum { LISTEN_SLOTS = 4 };
    HANDLE listen_hp[LISTEN_SLOTS];
    HANDLE listen_ev[LISTEN_SLOTS];
    OVERLAPPED listen_ov[LISTEN_SLOTS];
    int listen_armed[LISTEN_SLOTS];
    for (int i = 0; i < LISTEN_SLOTS; ++i) {
        listen_hp[i] = INVALID_HANDLE_VALUE;
        listen_ev[i] = CreateEventA(NULL, TRUE, FALSE, NULL);
        memset(&listen_ov[i], 0, sizeof(OVERLAPPED));
        listen_armed[i] = 0;
    }
    HANDLE busy_ev = CreateEventA(NULL, TRUE, FALSE, NULL);

    while (WaitForSingleObject(g_stop_event, 0) == WAIT_TIMEOUT) {
        int any_armed = 0;
        for (int i = 0; i < LISTEN_SLOTS; ++i) {
            if (listen_armed[i]) { any_armed = 1; continue; }
            HANDLE hp = CreateNamedPipeA(
                g_svc.pipe_name,
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                ZRQ_MAX_PIPE_INSTANCES,
                65536, 8192, g_svc.read_timeout_ms, &sa
            );
            if (hp == INVALID_HANDLE_VALUE) continue;
            ResetEvent(listen_ev[i]);
            memset(&listen_ov[i], 0, sizeof(OVERLAPPED));
            listen_ov[i].hEvent = listen_ev[i];
            BOOL ok = ConnectNamedPipe(hp, &listen_ov[i]);
            DWORD err = ok ? ERROR_SUCCESS : GetLastError();
            if (ok || err == ERROR_PIPE_CONNECTED) {
                SetEvent(listen_ev[i]);
                listen_hp[i] = hp;
                listen_armed[i] = 1;
                any_armed = 1;
            } else if (err == ERROR_IO_PENDING) {
                listen_hp[i] = hp;
                listen_armed[i] = 1;
                any_armed = 1;
            } else {
                CloseHandle(hp);
            }
        }
        if (!any_armed) {
            // All 8 pipe instances currently active in workers/queue — yield briefly instead of spinning!
            if (WaitForSingleObject(g_stop_event, 20) != WAIT_TIMEOUT) break;
            continue;
        }

        HANDLE wait_arr[LISTEN_SLOTS + 1];
        int slot_map[LISTEN_SLOTS];
        DWORD wcnt = 0;
        for (int i = 0; i < LISTEN_SLOTS; ++i) {
            if (listen_armed[i]) {
                slot_map[wcnt] = i;
                wait_arr[wcnt++] = listen_ev[i];
            }
        }
        wait_arr[wcnt] = g_stop_event;

        DWORD wr = WaitForMultipleObjects(wcnt + 1, wait_arr, FALSE, 50);
        if (wr == WAIT_OBJECT_0 + wcnt) break; // stop event
        if (wr == WAIT_TIMEOUT || wr >= WAIT_OBJECT_0 + wcnt) continue;

        int slot = slot_map[wr - WAIT_OBJECT_0];
        HANDLE ready_hp = listen_hp[slot];
        listen_hp[slot] = INVALID_HANDLE_VALUE;
        listen_armed[slot] = 0;

        // Bounded admission into fixed 6-worker pool (no per-client CreateThread!)
        int enqueued = 0;
        EnterCriticalSection(&g_svc.q_lock);
        if (g_svc.q_count < ZRQ_CLIENT_QUEUE_CAP && !g_svc.q_stopping) {
            uint32_t tail = (g_svc.q_head + g_svc.q_count) % ZRQ_CLIENT_QUEUE_CAP;
            g_svc.q_handles[tail] = ready_hp;
            g_svc.q_count++;
            enqueued = 1;
        }
        LeaveCriticalSection(&g_svc.q_lock);

        if (enqueued) {
            WakeConditionVariable(&g_svc.q_cv);
        } else {
            InterlockedIncrement64(&g_svc.rejected_clients);
            uint8_t busy_pkt[5] = { 1, 0, 0, 0, ZRQ_ST_BUSY };
            int dummy_to = 0;
            pipe_write_exact_deadline(ready_hp, busy_ev, busy_pkt, 5, 200, &dummy_to);
            DisconnectNamedPipe(ready_hp);
            CloseHandle(ready_hp);
        }
    }

    for (int i = 0; i < LISTEN_SLOTS; ++i) {
        if (listen_armed[i] && listen_hp[i] != INVALID_HANDLE_VALUE) {
            CancelIoEx(listen_hp[i], &listen_ov[i]);
            CloseHandle(listen_hp[i]);
        }
        if (listen_ev[i]) CloseHandle(listen_ev[i]);
    }

    // Graceful bounded shutdown of worker pool + remaining queued clients
    EnterCriticalSection(&g_svc.q_lock);
    g_svc.q_stopping = 1;
    while (g_svc.q_count > 0) {
        HANDLE qh = g_svc.q_handles[g_svc.q_head];
        g_svc.q_head = (g_svc.q_head + 1u) % ZRQ_CLIENT_QUEUE_CAP;
        g_svc.q_count--;
        DisconnectNamedPipe(qh);
        CloseHandle(qh);
    }
    LeaveCriticalSection(&g_svc.q_lock);
    WakeAllConditionVariable(&g_svc.q_cv);
    for (uint32_t wi = 0; wi < ZRQ_WORKER_POOL_SIZE; ++wi) {
        if (workers[wi]) { WaitForSingleObject(workers[wi], 3000); CloseHandle(workers[wi]); }
    }

    if (hLoader) { WaitForSingleObject(hLoader, 5000); CloseHandle(hLoader); }
    if (hHotplug) { WaitForSingleObject(hHotplug, 2000); CloseHandle(hHotplug); }
    LONG vc = InterlockedCompareExchange(&g_svc.vol_count, 0, 0);
    for (LONG i = 0; i < vc; ++i) {
        g_svc.vols[i].stop_watch = 1;
        if (g_svc.vols[i].h_watch_thread) { WaitForSingleObject(g_svc.vols[i].h_watch_thread, 2000); CloseHandle(g_svc.vols[i].h_watch_thread); }
        if (g_svc.vols[i].h_vol_query) CloseHandle(g_svc.vols[i].h_vol_query);
        zrqs2_unmap_volume(&g_svc.vols[i]);
    }
    CloseHandle(busy_ev);
    LocalFree(psd);
    CloseHandle(g_stop_event);
    DeleteCriticalSection(&g_svc.q_lock);
    return 0;
}

static char g_arg_drives[64] = "AUTO";
static char g_arg_sid[128] = "";
static char g_arg_pipe[128] = ZRQ_DEFAULT_PIPE_NAME;
static char g_arg_cache[512] = "";
static char g_arg_watch[512] = "";
static uint32_t g_arg_flags = 0;
static uint32_t g_arg_timeout_ms = ZRQ_DEFAULT_READ_MS;

static VOID WINAPI svc_ctrl_handler(DWORD ctrl) {
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        g_svc_status.dwCurrentState = SERVICE_STOP_PENDING;
        SetServiceStatus(g_svc_status_handle, &g_svc_status);
        if (g_stop_event) SetEvent(g_stop_event);
    }
}

static VOID WINAPI svc_main(DWORD argc, LPSTR* argv) {
    (void)argc; (void)argv;
    g_svc_status_handle = RegisterServiceCtrlHandlerA("ZrqFindSvc", svc_ctrl_handler);
    if (!g_svc_status_handle) return;
    memset(&g_svc_status, 0, sizeof(g_svc_status));
    g_svc_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svc_status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    g_svc_status.dwCurrentState = SERVICE_RUNNING;
    SetServiceStatus(g_svc_status_handle, &g_svc_status);

    run_engine_v2(1, g_arg_drives, strlen(g_arg_drives), g_arg_sid, strlen(g_arg_sid), g_arg_pipe, strlen(g_arg_pipe), g_arg_cache, strlen(g_arg_cache), g_arg_watch, strlen(g_arg_watch), g_arg_flags, g_arg_timeout_ms);

    g_svc_status.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(g_svc_status_handle, &g_svc_status);
}

static BOOL WINAPI console_ctrl_handler(DWORD ctrl) {
    if (ctrl == CTRL_C_EVENT || ctrl == CTRL_BREAK_EVENT || ctrl == CTRL_CLOSE_EVENT) {
        if (g_stop_event) SetEvent(g_stop_event);
        return TRUE;
    }
    return FALSE;
}

static void copy_arg(char* dst, size_t cap, const char* src, size_t len) {
    if (!src || len == 0) { dst[0] = '\0'; return; }
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

int32_t zrq_svc_run_service_v2(
    const char* drives, size_t dlen,
    const char* sid, size_t slen,
    const char* pipe_name, size_t plen,
    const char* cache_dir, size_t clen,
    const char* watch_dir, size_t wlen,
    uint32_t flags,
    uint32_t io_timeout_ms
) {
    copy_arg(g_arg_drives, sizeof(g_arg_drives), drives, dlen);
    copy_arg(g_arg_sid, sizeof(g_arg_sid), sid, slen);
    copy_arg(g_arg_pipe, sizeof(g_arg_pipe), pipe_name, plen);
    copy_arg(g_arg_cache, sizeof(g_arg_cache), cache_dir, clen);
    copy_arg(g_arg_watch, sizeof(g_arg_watch), watch_dir, wlen);
    g_arg_flags = flags;
    g_arg_timeout_ms = io_timeout_ms;
    SERVICE_TABLE_ENTRYA tbl[] = { { (LPSTR)"ZrqFindSvc", svc_main }, { NULL, NULL } };
    return StartServiceCtrlDispatcherA(tbl) ? 0 : -1;
}

int32_t zrq_svc_run_console_v2(
    const char* drives, size_t dlen,
    const char* sid, size_t slen,
    const char* pipe_name, size_t plen,
    const char* cache_dir, size_t clen,
    const char* watch_dir, size_t wlen,
    uint32_t flags,
    uint32_t io_timeout_ms
) {
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    return run_engine_v2(0, drives, dlen, sid, slen, pipe_name, plen, cache_dir, clen, watch_dir, wlen, flags, io_timeout_ms);
}
