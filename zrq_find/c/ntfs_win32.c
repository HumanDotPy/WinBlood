#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <immintrin.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "zrq_proto.h"

typedef struct {
    uint64_t volumes_scanned;
    uint64_t total_entries;
    uint64_t files_count;
    uint64_t dirs_count;
    uint64_t bytes_written;
    uint64_t elapsed_ms;
    uint64_t last_error;
} ZrqScanStats;

// Flat arena for UTF-8 strings during MFT reconstruction
typedef struct {
    char* data;
    size_t len;
    size_t cap;
} StrArena;

static int arena_init(StrArena* a, size_t cap) {
    a->data = (char*)malloc(cap);
    a->len = 0;
    a->cap = a->data ? cap : 0;
    return a->data != NULL;
}

static uint32_t arena_push(StrArena* a, const char* s, size_t n) {
    if (a->len + n + 1 > a->cap) {
        size_t ncap = a->cap ? a->cap * 2 : (4 * 1024 * 1024);
        while (ncap < a->len + n + 1) ncap *= 2;
        char* p = (char*)realloc(a->data, ncap);
        if (!p) return UINT32_MAX;
        a->data = p;
        a->cap = ncap;
    }
    uint32_t off = (uint32_t)a->len;
    memcpy(a->data + off, s, n);
    a->data[off + n] = '\0';
    a->len += n + 1;
    return off;
}

typedef struct {
    uint64_t frn;
    uint64_t parent_frn;
    uint32_t name_off;
    uint16_t name_len;
    uint8_t is_dir;
    uint8_t pad;
} MftNode;

typedef struct {
    uint64_t key;
    uint32_t val; // node index + 1 (0 = empty)
} FrnSlot;

static inline uint64_t hash_u64(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

typedef struct {
    FrnSlot* slots;
    size_t mask;
    size_t count;
} FrnMap;

static int frn_map_init(FrnMap* m, size_t pow2_cap) {
    m->slots = (FrnSlot*)calloc(pow2_cap, sizeof(FrnSlot));
    m->mask = pow2_cap - 1;
    m->count = 0;
    return m->slots != NULL;
}

static int frn_map_grow(FrnMap* m) {
    size_t ncap = (m->mask + 1) * 2;
    FrnSlot* ns = (FrnSlot*)calloc(ncap, sizeof(FrnSlot));
    if (!ns) return 0;
    size_t nmask = ncap - 1;
    for (size_t i = 0; i <= m->mask; ++i) {
        if (m->slots[i].val != 0) {
            size_t idx = (size_t)(hash_u64(m->slots[i].key) & nmask);
            while (ns[idx].val != 0) idx = (idx + 1) & nmask;
            ns[idx] = m->slots[i];
        }
    }
    free(m->slots);
    m->slots = ns;
    m->mask = nmask;
    return 1;
}

static int frn_map_put(FrnMap* m, uint64_t key, uint32_t node_idx) {
    if ((m->count + 1) * 10 >= (m->mask + 1) * 7) {
        if (!frn_map_grow(m)) return 0;
    }
    size_t idx = (size_t)(hash_u64(key) & m->mask);
    while (m->slots[idx].val != 0) {
        if (m->slots[idx].key == key) {
            m->slots[idx].val = node_idx + 1;
            return 1;
        }
        idx = (idx + 1) & m->mask;
    }
    m->slots[idx].key = key;
    m->slots[idx].val = node_idx + 1;
    m->count++;
    return 1;
}

static uint32_t frn_map_get(const FrnMap* m, uint64_t key) {
    size_t idx = (size_t)(hash_u64(key) & m->mask);
    while (m->slots[idx].val != 0) {
        if (m->slots[idx].key == key) return m->slots[idx].val - 1;
        idx = (idx + 1) & m->mask;
    }
    return UINT32_MAX;
}

// Buffered binary index writer:
// Format ZRQF1:
//   [5 bytes magic "ZRQF1"] [u8 version=1] [u64 entry_count LE] [u64 timestamp_sec LE]
//   Records: [u8 flags (bit0=is_dir)] [u16 path_len LE] [path_len UTF-8 bytes]
typedef struct {
    FILE* fp;
    uint8_t* buf;
    size_t pos;
    size_t cap;
    uint64_t bytes_written;
    uint64_t entries;
    uint64_t files;
    uint64_t dirs;
} IdxWriter;

static void writer_flush(IdxWriter* w) {
    if (w->pos > 0 && w->fp) {
        fwrite(w->buf, 1, w->pos, w->fp);
        w->bytes_written += w->pos;
        w->pos = 0;
    }
}

static void writer_put_record(IdxWriter* w, uint8_t is_dir, const char* path, size_t plen) {
    if (plen == 0 || plen > 32760) return;
    if (w->pos + 3 + plen > w->cap) writer_flush(w);
    w->buf[w->pos++] = is_dir ? 1 : 0;
    w->buf[w->pos++] = (uint8_t)(plen & 0xFF);
    w->buf[w->pos++] = (uint8_t)((plen >> 8) & 0xFF);
    memcpy(w->buf + w->pos, path, plen);
    w->pos += plen;
    w->entries++;
    if (is_dir) w->dirs++; else w->files++;
}

static int scan_one_mft_volume(char drive, IdxWriter* w, uint64_t* err_out) {
    char vol_path[16];
    snprintf(vol_path, sizeof(vol_path), "\\\\.\\%c:", drive);
    HANDLE hVol = CreateFileA(
        vol_path,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL,
        OPEN_EXISTING,
        0,
        NULL
    );
    if (hVol == INVALID_HANDLE_VALUE) {
        if (err_out) *err_out = GetLastError();
        return 0;
    }

    USN_JOURNAL_DATA_V0 ujd;
    memset(&ujd, 0, sizeof(ujd));
    DWORD br = 0;
    USN high_usn = MAXLONGLONG;
    if (DeviceIoControl(hVol, FSCTL_QUERY_USN_JOURNAL, NULL, 0, &ujd, sizeof(ujd), &br, NULL)) {
        high_usn = ujd.NextUsn;
    }

    size_t nodes_cap = 131072;
    size_t nodes_len = 0;
    MftNode* nodes = (MftNode*)malloc(nodes_cap * sizeof(MftNode));
    StrArena arena;
    FrnMap map;
    if (!nodes || !arena_init(&arena, 8 * 1024 * 1024) || !frn_map_init(&map, 262144)) {
        free(nodes);
        CloseHandle(hVol);
        return 0;
    }

    MFT_ENUM_DATA_V0 med;
    memset(&med, 0, sizeof(med));
    med.StartFileReferenceNumber = 0;
    med.LowUsn = 0;
    med.HighUsn = high_usn;

    const DWORD BUF_SZ = 64 * 1024;
    uint8_t* iobuf = (uint8_t*)malloc(BUF_SZ);
    char utf8_tmp[1024];
    if (!iobuf) {
        free(nodes); free(arena.data); free(map.slots); CloseHandle(hVol);
        return 0;
    }

    while (DeviceIoControl(hVol, FSCTL_ENUM_USN_DATA, &med, sizeof(med), iobuf, BUF_SZ, &br, NULL)) {
        if (br <= sizeof(USN)) break;
        DWORD offset = sizeof(USN);
        while (offset + sizeof(USN_RECORD_V2) <= br) {
            USN_RECORD_V2* rec = (USN_RECORD_V2*)(iobuf + offset);
            if (rec->RecordLength == 0 || offset + rec->RecordLength > br) break;
            if (rec->MajorVersion == 2 && rec->FileNameLength > 0) {
                int wchars = rec->FileNameLength / 2;
                WCHAR* wname = (WCHAR*)((uint8_t*)rec + rec->FileNameOffset);
                int ulen = WideCharToMultiByte(CP_UTF8, 0, wname, wchars, utf8_tmp, (int)sizeof(utf8_tmp) - 1, NULL, NULL);
                if (ulen > 0) {
                    if (nodes_len == nodes_cap) {
                        size_t ncap = nodes_cap * 2;
                        MftNode* np = (MftNode*)realloc(nodes, ncap * sizeof(MftNode));
                        if (!np) break;
                        nodes = np;
                        nodes_cap = ncap;
                    }
                    uint32_t off = arena_push(&arena, utf8_tmp, (size_t)ulen);
                    if (off != UINT32_MAX) {
                        uint32_t ni = (uint32_t)nodes_len++;
                        uint64_t frn = rec->FileReferenceNumber & 0x0000FFFFFFFFFFFFULL;
                        uint64_t pfrn = rec->ParentFileReferenceNumber & 0x0000FFFFFFFFFFFFULL;
                        nodes[ni].frn = frn;
                        nodes[ni].parent_frn = pfrn;
                        nodes[ni].name_off = off;
                        nodes[ni].name_len = (uint16_t)ulen;
                        nodes[ni].is_dir = (rec->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
                        nodes[ni].pad = 0;
                        if (nodes[ni].is_dir) {
                            frn_map_put(&map, frn, ni);
                        }
                    }
                }
            }
            offset += rec->RecordLength;
        }
        med.StartFileReferenceNumber = *(DWORDLONG*)iobuf;
    }

    // Reconstruct full paths from parent directory chain (NTFS root FRN is 5)
    char path_buf[4096];
    const MftNode* chain[128];
    for (size_t i = 0; i < nodes_len; ++i) {
        const MftNode* cur = &nodes[i];
        // Skip internal NTFS metafiles ($MFT, $LogFile, etc. directly under root)
        if (cur->parent_frn == 5 && cur->name_len > 0 && arena.data[cur->name_off] == '$') continue;
        int depth = 0;
        uint64_t p = cur->parent_frn;
        int ok = 1;
        while (p != 5 && depth < 120) {
            uint32_t pi = frn_map_get(&map, p);
            if (pi == UINT32_MAX) { ok = 0; break; }
            const MftNode* pn = &nodes[pi];
            // Skip $Recycle.Bin & System Volume Information trees
            if (pn->parent_frn == 5 && pn->name_len > 0 && arena.data[pn->name_off] == '$') { ok = 0; break; }
            chain[depth++] = pn;
            if (pn->parent_frn == p) { ok = 0; break; }
            p = pn->parent_frn;
        }
        if (!ok) continue;
        size_t pos = 0;
        path_buf[pos++] = (char)(drive >= 'a' && drive <= 'z' ? drive - 32 : drive);
        path_buf[pos++] = ':';
        path_buf[pos++] = '\\';
        for (int d = depth - 1; d >= 0; --d) {
            if (pos + chain[d]->name_len + 2 >= sizeof(path_buf)) { ok = 0; break; }
            memcpy(path_buf + pos, arena.data + chain[d]->name_off, chain[d]->name_len);
            pos += chain[d]->name_len;
            path_buf[pos++] = '\\';
        }
        if (!ok || pos + cur->name_len + 1 >= sizeof(path_buf)) continue;
        memcpy(path_buf + pos, arena.data + cur->name_off, cur->name_len);
        pos += cur->name_len;
        writer_put_record(w, cur->is_dir, path_buf, pos);
    }

    free(iobuf);
    free(nodes);
    free(arena.data);
    free(map.slots);
    CloseHandle(hVol);
    return 1;
}

static int skip_dir_name(const WCHAR* name) {
    if (name[0] == L'.' && (name[1] == L'\0' || (name[1] == L'.' && name[2] == L'\0'))) return 1;
    if (_wcsicmp(name, L"$RECYCLE.BIN") == 0) return 1;
    if (_wcsicmp(name, L"System Volume Information") == 0) return 1;
    if (_wcsicmp(name, L"node_modules") == 0) return 1;
    if (_wcsicmp(name, L".venv") == 0) return 1;
    if (_wcsicmp(name, L".git") == 0) return 1;
    return 0;
}

static void scan_dir_recursive(const WCHAR* wdir, IdxWriter* w, int depth) {
    if (depth > 48) return;
    size_t dlen = wcslen(wdir);
    if (dlen + 4 >= 32000) return;
    WCHAR* pattern = (WCHAR*)malloc((dlen + 4) * sizeof(WCHAR));
    if (!pattern) return;
    memcpy(pattern, wdir, dlen * sizeof(WCHAR));
    if (dlen > 0 && pattern[dlen - 1] != L'\\') pattern[dlen++] = L'\\';
    pattern[dlen] = L'*';
    pattern[dlen + 1] = L'\0';

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(
        pattern,
        FindExInfoBasic,
        &fd,
        FindExSearchNameMatch,
        NULL,
        FIND_FIRST_EX_LARGE_FETCH
    );
    if (h == INVALID_HANDLE_VALUE) {
        free(pattern);
        return;
    }

    char utf8[4096];
    do {
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
            continue;
        }
        int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        int is_reparse = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        if (is_dir && (is_reparse || skip_dir_name(fd.cFileName))) continue;

        size_t flen = wcslen(fd.cFileName);
        size_t full_wlen = dlen + flen;
        WCHAR* full_w = (WCHAR*)malloc((full_wlen + 1) * sizeof(WCHAR));
        if (!full_w) continue;
        memcpy(full_w, pattern, dlen * sizeof(WCHAR));
        memcpy(full_w + dlen, fd.cFileName, (flen + 1) * sizeof(WCHAR));

        int ulen = WideCharToMultiByte(CP_UTF8, 0, full_w, (int)full_wlen, utf8, (int)sizeof(utf8) - 1, NULL, NULL);
        if (ulen > 0) {
            writer_put_record(w, (uint8_t)is_dir, utf8, (size_t)ulen);
        }
        if (is_dir) {
            scan_dir_recursive(full_w, w, depth + 1);
        }
        free(full_w);
    } while (FindNextFileW(h, &fd));

    FindClose(h);
    free(pattern);
}

static int finalize_writer(IdxWriter* w, FILE* fp, uint64_t ts_sec) {
    writer_flush(w);
    if (fseek(fp, 6, SEEK_SET) == 0) {
        fwrite(&w->entries, sizeof(uint64_t), 1, fp);
        fwrite(&ts_sec, sizeof(uint64_t), 1, fp);
    }
    fclose(fp);
    free(w->buf);
    return 0;
}

static FILE* open_idx_writer(const char* out_path, IdxWriter* w) {
    memset(w, 0, sizeof(*w));
    FILE* fp = fopen(out_path, "wb");
    if (!fp) return NULL;
    w->fp = fp;
    w->cap = 256 * 1024;
    w->buf = (uint8_t*)malloc(w->cap);
    if (!w->buf) { fclose(fp); return NULL; }
    uint8_t hdr[22];
    memcpy(hdr, "ZRQF1", 5);
    hdr[5] = 1;
    memset(hdr + 6, 0, 16);
    fwrite(hdr, 1, sizeof(hdr), fp);
    w->bytes_written = sizeof(hdr);
    return fp;
}

static uint64_t now_unix_sec(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (t / 10000000ULL) - 11644473600ULL;
}

int32_t zrq_find_scan_mft(const char* drives_csv, size_t drives_len, const char* out_path, size_t out_len, ZrqScanStats* stats) {
    if (!drives_csv || !out_path || !stats) return -1;
    memset(stats, 0, sizeof(*stats));
    uint64_t t0 = GetTickCount64();

    char out_z[1024];
    if (out_len >= sizeof(out_z)) return -2;
    memcpy(out_z, out_path, out_len);
    out_z[out_len] = '\0';

    IdxWriter w;
    FILE* fp = open_idx_writer(out_z, &w);
    if (!fp) { stats->last_error = GetLastError(); return -3; }

    for (size_t i = 0; i < drives_len; ++i) {
        char c = drives_csv[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
            if (scan_one_mft_volume(c, &w, &stats->last_error)) {
                stats->volumes_scanned++;
            }
        }
    }

    finalize_writer(&w, fp, now_unix_sec());
    stats->total_entries = w.entries;
    stats->files_count = w.files;
    stats->dirs_count = w.dirs;
    stats->bytes_written = w.bytes_written;
    stats->elapsed_ms = GetTickCount64() - t0;
    return stats->volumes_scanned > 0 ? 0 : -4;
}

int32_t zrq_find_scan_dirs(const char* dirs_semi, size_t dirs_len, const char* out_path, size_t out_len, ZrqScanStats* stats) {
    if (!dirs_semi || !out_path || !stats) return -1;
    memset(stats, 0, sizeof(*stats));
    uint64_t t0 = GetTickCount64();

    char out_z[1024];
    if (out_len >= sizeof(out_z)) return -2;
    memcpy(out_z, out_path, out_len);
    out_z[out_len] = '\0';

    IdxWriter w;
    FILE* fp = open_idx_writer(out_z, &w);
    if (!fp) { stats->last_error = GetLastError(); return -3; }

    size_t start = 0;
    while (start < dirs_len) {
        size_t end = start;
        while (end < dirs_len && dirs_semi[end] != ';') end++;
        size_t seg_len = end - start;
        if (seg_len > 0 && seg_len < 1024) {
            char seg[1024];
            memcpy(seg, dirs_semi + start, seg_len);
            seg[seg_len] = '\0';
            WCHAR wseg[1024];
            int wn = MultiByteToWideChar(CP_UTF8, 0, seg, -1, wseg, 1024);
            if (wn > 0) {
                scan_dir_recursive(wseg, &w, 0);
                stats->volumes_scanned++;
            }
        }
        start = end + 1;
    }

    finalize_writer(&w, fp, now_unix_sec());
    stats->total_entries = w.entries;
    stats->files_count = w.files;
    stats->dirs_count = w.dirs;
    stats->bytes_written = w.bytes_written;
    stats->elapsed_ms = GetTickCount64() - t0;
    return 0;
}

// ============================================================================
// High-throughput 8-thread MapViewOfFile parallel query engine over ZRQF1
// ============================================================================

static uint8_t g_lower_tbl[256];
static int g_lower_init = 0;

static void init_lower_tbl(void) {
    if (g_lower_init) return;
    for (int i = 0; i < 256; ++i) {
        g_lower_tbl[i] = (i >= 'A' && i <= 'Z') ? (uint8_t)(i + 32) : (uint8_t)i;
    }
    g_lower_init = 1;
}

static inline int is_valid_rec_at(const uint8_t* base, size_t len, size_t pos) {
    if (pos + 6 > len) return 0;
    uint8_t fl = base[pos];
    if (fl > 1) return 0;
    uint16_t plen = (uint16_t)base[pos + 1] | ((uint16_t)base[pos + 2] << 8);
    if (plen < 4 || plen > 4096 || pos + 3 + plen > len) return 0;
    uint8_t d = base[pos + 3];
    if (!((d >= 'A' && d <= 'Z') || (d >= 'a' && d <= 'z'))) return 0;
    if (base[pos + 4] != ':' || base[pos + 5] != '\\') return 0;
    return 1;
}

// Resync to exact record boundary >= start_pos by verifying 2 consecutive valid ZRQF1 headers (or EOF).
static size_t find_record_boundary(const uint8_t* base, size_t len, size_t start_pos) {
    if (start_pos <= 22) return 22;
    size_t p = start_pos;
    while (p + 6 <= len) {
        if (is_valid_rec_at(base, len, p)) {
            uint16_t plen = (uint16_t)base[p + 1] | ((uint16_t)base[p + 2] << 8);
            size_t next = p + 3 + plen;
            if (next == len || is_valid_rec_at(base, len, next)) {
                return p;
            }
        }
        p++;
    }
    return len;
}

static inline int c_contains_ci(const uint8_t* hay, size_t hlen, const uint8_t* needle_lo, size_t nlen) {
    if (nlen == 0) return 1;
    if (nlen > hlen) return 0;
    uint8_t c0_lo = needle_lo[0];
    uint8_t c0_hi = (c0_lo >= 'a' && c0_lo <= 'z') ? (uint8_t)(c0_lo - 32) : c0_lo;
    size_t last = hlen - nlen;
    size_t i = 0;

    if (nlen == 1) {
#ifdef __AVX2__
        __m256i v0_lo = _mm256_set1_epi8((char)c0_lo);
        __m256i v0_hi = _mm256_set1_epi8((char)c0_hi);
        for (; i + 32 <= hlen; i += 32) {
            __m256i blk = _mm256_loadu_si256((const __m256i*)(hay + i));
            __m256i eq = _mm256_or_si256(_mm256_cmpeq_epi8(blk, v0_lo), _mm256_cmpeq_epi8(blk, v0_hi));
            if (_mm256_movemask_epi8(eq)) return 1;
        }
#endif
        for (; i <= last; ++i) {
            if (hay[i] == c0_lo || hay[i] == c0_hi) return 1;
        }
        return 0;
    }

    uint8_t c1_lo = needle_lo[nlen - 1];
    uint8_t c1_hi = (c1_lo >= 'a' && c1_lo <= 'z') ? (uint8_t)(c1_lo - 32) : c1_lo;
#ifdef __AVX2__
    __m256i v0_lo = _mm256_set1_epi8((char)c0_lo);
    __m256i v0_hi = _mm256_set1_epi8((char)c0_hi);
    __m256i v1_lo = _mm256_set1_epi8((char)c1_lo);
    __m256i v1_hi = _mm256_set1_epi8((char)c1_hi);
    for (; i + 32 <= last + 1; i += 32) {
        __m256i b0 = _mm256_loadu_si256((const __m256i*)(hay + i));
        __m256i b1 = _mm256_loadu_si256((const __m256i*)(hay + i + nlen - 1));
        __m256i m0 = _mm256_or_si256(_mm256_cmpeq_epi8(b0, v0_lo), _mm256_cmpeq_epi8(b0, v0_hi));
        __m256i m1 = _mm256_or_si256(_mm256_cmpeq_epi8(b1, v1_lo), _mm256_cmpeq_epi8(b1, v1_hi));
        uint32_t mask = (uint32_t)_mm256_movemask_epi8(_mm256_and_si256(m0, m1));
        while (mask) {
            unsigned long bit = 0;
            _BitScanForward(&bit, mask);
            size_t pos = i + (size_t)bit;
            size_t j = 1;
            for (; j + 1 < nlen; ++j) {
                if (g_lower_tbl[hay[pos + j]] != needle_lo[j]) break;
            }
            if (j + 1 >= nlen) return 1;
            mask &= mask - 1;
        }
    }
#endif
    for (; i <= last; ++i) {
        uint8_t h0 = hay[i];
        if (h0 != c0_lo && h0 != c0_hi) continue;
        uint8_t hl = hay[i + nlen - 1];
        if (hl != c1_lo && hl != c1_hi) continue;
        size_t j = 1;
        for (; j + 1 < nlen; ++j) {
            if (g_lower_tbl[hay[i + j]] != needle_lo[j]) break;
        }
        if (j + 1 >= nlen) return 1;
    }
    return 0;
}

static inline int c_eq_ci(const uint8_t* a, size_t alen, const uint8_t* b_lo, size_t blen) {
    if (alen != blen) return 0;
    for (size_t i = 0; i < alen; ++i) {
        if (g_lower_tbl[a[i]] != b_lo[i]) return 0;
    }
    return 1;
}

static inline int c_starts_ci(const uint8_t* hay, size_t hlen, const uint8_t* pref_lo, size_t plen) {
    if (plen > hlen) return 0;
    for (size_t i = 0; i < plen; ++i) {
        if (g_lower_tbl[hay[i]] != pref_lo[i]) return 0;
    }
    return 1;
}

typedef struct {
    uint64_t score;
    uint32_t offset;
    uint16_t plen;
    uint8_t is_dir;
    uint8_t pad;
} HitItem;

typedef struct {
    const uint8_t* base;
    size_t start;
    size_t end;
    uint8_t tok_buf[8][128];
    size_t tok_len[8];
    int n_toks;
    uint8_t ext_lo[32];
    size_t ext_len;
    uint8_t drive_lo;
    uint8_t files_only;
    uint8_t dirs_only;
    size_t limit;
    HitItem hits[128];
    size_t hit_count;
    uint64_t matched;
} ShardCtx;

static DWORD WINAPI shard_worker(LPVOID arg) {
    ShardCtx* ctx = (ShardCtx*)arg;
    const uint8_t* base = ctx->base;
    size_t pos = ctx->start;
    size_t end = ctx->end;
    size_t limit = ctx->limit;
    if (limit > 128) limit = 128;

    while (pos + 3 <= end) {
        uint8_t flags = base[pos];
        uint16_t plen = (uint16_t)base[pos + 1] | ((uint16_t)base[pos + 2] << 8);
        pos += 3;
        if (plen == 0 || pos + plen > end) break;
        const uint8_t* p = base + pos;
        size_t rec_off = pos;
        pos += plen;

        uint8_t is_dir = (flags & 1);
        if (ctx->files_only && is_dir) continue;
        if (ctx->dirs_only && !is_dir) continue;
        if (ctx->drive_lo != 0) {
            if (plen < 2 || g_lower_tbl[p[0]] != ctx->drive_lo || p[1] != ':') continue;
        }
        if (ctx->ext_len > 0) {
            if (plen <= ctx->ext_len || p[plen - ctx->ext_len - 1] != '.') continue;
            if (!c_eq_ci(p + plen - ctx->ext_len, ctx->ext_len, ctx->ext_lo, ctx->ext_len)) continue;
        }

        // Fast-reject on first token against full path before computing basename
        if (ctx->n_toks > 0 && !c_contains_ci(p, plen, ctx->tok_buf[0], ctx->tok_len[0])) {
            continue;
        }

        // Check remaining tokens
        int all_ok = 1;
        for (int t = 1; t < ctx->n_toks; ++t) {
            if (!c_contains_ci(p, plen, ctx->tok_buf[t], ctx->tok_len[t])) {
                all_ok = 0;
                break;
            }
        }
        if (!all_ok) continue;

        // Compute basename for exact ranking parity with Blood score_entry
        size_t bstart = plen;
        while (bstart > 0) {
            bstart--;
            if (p[bstart] == '\\' || p[bstart] == '/') { bstart++; break; }
        }
        const uint8_t* bname = p + bstart;
        size_t blen = plen - bstart;

        uint64_t score = 100;
        for (int t = 0; t < ctx->n_toks; ++t) {
            const uint8_t* tb = ctx->tok_buf[t];
            size_t tl = ctx->tok_len[t];
            if (c_eq_ci(bname, blen, tb, tl)) score += 1000;
            else if (c_starts_ci(bname, blen, tb, tl)) score += 450;
            else if (c_contains_ci(bname, blen, tb, tl)) score += 220;
            else score += 60;
        }
        uint64_t pen = plen > 95 ? 95 : plen;
        score -= pen;

        ctx->matched++;
        if (ctx->hit_count < limit || score > ctx->hits[ctx->hit_count - 1].score) {
            HitItem item = { score, (uint32_t)rec_off, plen, is_dir, 0 };
            size_t k = ctx->hit_count < limit ? ctx->hit_count++ : limit - 1;
            ctx->hits[k] = item;
            while (k > 0 && ctx->hits[k].score > ctx->hits[k - 1].score) {
                HitItem tmp = ctx->hits[k - 1];
                ctx->hits[k - 1] = ctx->hits[k];
                ctx->hits[k] = tmp;
                k--;
            }
        }
    }
    return 0;
}

typedef struct {
    uint64_t index_entries;
    uint64_t matched_total;
    uint64_t returned;
    uint64_t out_bytes;
    uint64_t elapsed_us;
} ZrqQueryMeta;

// Queries a ZRQF1 file using 8-thread MapViewOfFile parallel scan.
// Writes winning records into `out_buf` as `[u64 score LE][u8 is_dir][u16 plen LE][utf8 path]`.
int32_t zrq_find_query_mmap(
    const char* idx_path, size_t idx_len,
    const char* toks_tab, size_t toks_len,
    const char* ext, size_t ext_len,
    uint8_t drive, uint8_t files_only, uint8_t dirs_only, uint64_t limit,
    uint8_t* out_buf, size_t out_cap,
    ZrqQueryMeta* meta
) {
    if (!idx_path || !out_buf || !meta) return -1;
    memset(meta, 0, sizeof(*meta));
    init_lower_tbl();

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    char path_z[1024];
    if (idx_len >= sizeof(path_z)) return -2;
    memcpy(path_z, idx_path, idx_len);
    path_z[idx_len] = '\0';

    HANDLE hf = CreateFileA(path_z, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return -3;
    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart < 22) { CloseHandle(hf); return -4; }
    size_t len = (size_t)fsz.QuadPart;

    HANDLE hmap = CreateFileMappingA(hf, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!hmap) { CloseHandle(hf); return -5; }
    const uint8_t* base = (const uint8_t*)MapViewOfFile(hmap, FILE_MAP_READ, 0, 0, 0);
    if (!base) { CloseHandle(hmap); CloseHandle(hf); return -6; }

    if (memcmp(base, "ZRQF1", 5) != 0 || base[5] != 1) {
        UnmapViewOfFile(base); CloseHandle(hmap); CloseHandle(hf);
        return -7;
    }
    uint64_t entries = 0;
    memcpy(&entries, base + 6, sizeof(uint64_t));
    meta->index_entries = entries;

    // Parse tab-separated tokens (up to 8)
    ShardCtx tmpl;
    memset(&tmpl, 0, sizeof(tmpl));
    tmpl.base = base;
    tmpl.drive_lo = g_lower_tbl[drive];
    tmpl.files_only = files_only;
    tmpl.dirs_only = dirs_only;
    tmpl.limit = (limit == 0 || limit > 128) ? 25 : (size_t)limit;
    if (ext && ext_len > 0 && ext_len < sizeof(tmpl.ext_lo)) {
        for (size_t i = 0; i < ext_len; ++i) tmpl.ext_lo[i] = g_lower_tbl[(uint8_t)ext[i]];
        tmpl.ext_len = ext_len;
    }
    if (toks_tab && toks_len > 0) {
        size_t s = 0;
        while (s < toks_len && tmpl.n_toks < 8) {
            size_t e = s;
            while (e < toks_len && toks_tab[e] != '\t') e++;
            size_t tl = e - s;
            if (tl > 0 && tl < 128) {
                int idx = tmpl.n_toks++;
                for (size_t k = 0; k < tl; ++k) tmpl.tok_buf[idx][k] = g_lower_tbl[(uint8_t)toks_tab[s + k]];
                tmpl.tok_len[idx] = tl;
            }
            s = e + 1;
        }
    }

    // Choose thread count (1 for small indexes < 2 MB, 8 for multi-MB MFT indexes)
    int n_threads = (len >= 2 * 1024 * 1024) ? 8 : 1;
    ShardCtx shards[8];
    HANDLE threads[8];
    size_t boundaries[9];
    boundaries[0] = 22;
    boundaries[n_threads] = len;
    for (int i = 1; i < n_threads; ++i) {
        size_t approx = 22 + ((len - 22) * (size_t)i) / (size_t)n_threads;
        boundaries[i] = find_record_boundary(base, len, approx);
    }

    for (int i = 0; i < n_threads; ++i) {
        shards[i] = tmpl;
        shards[i].start = boundaries[i];
        shards[i].end = boundaries[i + 1];
        if (i < n_threads - 1) {
            threads[i] = CreateThread(NULL, 0, shard_worker, &shards[i], 0, NULL);
        } else {
            threads[i] = NULL;
            shard_worker(&shards[i]);
        }
    }
    for (int i = 0; i < n_threads - 1; ++i) {
        if (threads[i]) {
            WaitForSingleObject(threads[i], INFINITE);
            CloseHandle(threads[i]);
        }
    }

    // Merge shard top-K hits into global top-K
    HitItem merged[128];
    size_t mcount = 0;
    size_t lim = tmpl.limit;
    uint64_t matched_total = 0;
    for (int i = 0; i < n_threads; ++i) {
        matched_total += shards[i].matched;
        for (size_t j = 0; j < shards[i].hit_count; ++j) {
            HitItem it = shards[i].hits[j];
            if (mcount < lim || it.score > merged[mcount - 1].score) {
                size_t k = mcount < lim ? mcount++ : lim - 1;
                merged[k] = it;
                while (k > 0 && merged[k].score > merged[k - 1].score) {
                    HitItem tmp = merged[k - 1];
                    merged[k - 1] = merged[k];
                    merged[k] = tmp;
                    k--;
                }
            }
        }
    }

    // Serialize merged top-K back into caller's Blood buffer
    size_t opos = 0;
    uint64_t ret = 0;
    for (size_t i = 0; i < mcount; ++i) {
        size_t need = 8 + 1 + 2 + merged[i].plen;
        if (opos + need > out_cap) break;
        memcpy(out_buf + opos, &merged[i].score, 8);
        opos += 8;
        out_buf[opos++] = merged[i].is_dir;
        out_buf[opos++] = (uint8_t)(merged[i].plen & 0xFF);
        out_buf[opos++] = (uint8_t)((merged[i].plen >> 8) & 0xFF);
        memcpy(out_buf + opos, base + merged[i].offset, merged[i].plen);
        opos += merged[i].plen;
        ret++;
    }

    UnmapViewOfFile(base);
    CloseHandle(hmap);
    CloseHandle(hf);

    QueryPerformanceCounter(&t1);
    meta->matched_total = matched_total;
    meta->returned = ret;
    meta->out_bytes = opos;
    meta->elapsed_us = (uint64_t)(((t1.QuadPart - t0.QuadPart) * 1000000ULL) / (uint64_t)freq.QuadPart);
    return 0;
}

// ============================================================================
// Live Named Pipe Client Helpers (\\.\pipe\zrq-find)
// ============================================================================

int32_t zrq_find_pipe_query(
    const char* scope, size_t scope_len,
    const char* toks_tab, size_t toks_len,
    const char* ext, size_t ext_len,
    uint8_t drive, uint8_t flags, uint64_t min_size, uint64_t limit,
    uint8_t* resp_buf, size_t resp_cap, uint64_t* resp_len_out
) {
    if (!resp_buf || !resp_len_out) return -1;
    *resp_len_out = 0;
    if (20u + scope_len + ext_len + toks_len > ZRQ_MAX_REQ_BYTES) return -2;
    uint8_t req[ZRQ_MAX_REQ_BYTES];
    req[0] = ZRQ_OP_QUERY;
    req[1] = drive;
    req[2] = flags;
    req[3] = 0;
    zrq_put_u16(req + 4, (uint16_t)(limit > 128 ? 128 : limit));
    zrq_put_u16(req + 6, (uint16_t)scope_len);
    zrq_put_u16(req + 8, (uint16_t)ext_len);
    zrq_put_u16(req + 10, (uint16_t)toks_len);
    zrq_put_u64(req + 12, min_size);
    size_t pos = 20;
    if (scope_len > 0) { memcpy(req + pos, scope, scope_len); pos += scope_len; }
    if (ext_len > 0) { memcpy(req + pos, ext, ext_len); pos += ext_len; }
    if (toks_len > 0) { memcpy(req + pos, toks_tab, toks_len); pos += toks_len; }

    uint32_t rlen = 0;
    int rc = zrq_pipe_transact(req, (uint32_t)pos, resp_buf, (uint32_t)resp_cap, &rlen);
    if (rc != 0) return rc;
    *resp_len_out = rlen;
    return 0;
}

int32_t zrq_find_pipe_du(
    const char* path, size_t path_len, uint64_t limit,
    uint8_t* resp_buf, size_t resp_cap, uint64_t* resp_len_out
) {
    if (!resp_buf || !resp_len_out) return -1;
    *resp_len_out = 0;
    if (6u + path_len > ZRQ_MAX_REQ_BYTES) return -2;
    uint8_t req[ZRQ_MAX_REQ_BYTES];
    req[0] = ZRQ_OP_DU;
    req[1] = 0;
    zrq_put_u16(req + 2, (uint16_t)(limit > 128 ? 128 : limit));
    zrq_put_u16(req + 4, (uint16_t)path_len);
    if (path_len > 0) memcpy(req + 6, path, path_len);

    uint32_t rlen = 0;
    int rc = zrq_pipe_transact(req, (uint32_t)(6u + path_len), resp_buf, (uint32_t)resp_cap, &rlen);
    if (rc != 0) return rc;
    *resp_len_out = rlen;
    return 0;
}

int32_t zrq_find_pipe_status(
    uint8_t* resp_buf, size_t resp_cap, uint64_t* resp_len_out
) {
    if (!resp_buf || !resp_len_out) return -1;
    *resp_len_out = 0;
    uint8_t req[1] = { ZRQ_OP_STATUS };
    uint32_t rlen = 0;
    int rc = zrq_pipe_transact(req, 1, resp_buf, (uint32_t)resp_cap, &rlen);
    if (rc != 0) return rc;
    *resp_len_out = rlen;
    return 0;
}

int32_t zrq_find_pipe_query_v2(
    const char* scope, size_t scope_len,
    const char* toks_tab, size_t toks_len,
    const char* ext, size_t ext_len,
    const char* content, size_t content_len,
    uint8_t drive, uint8_t flags, uint8_t sort_mode,
    uint64_t min_size, uint64_t max_size,
    uint32_t min_mtime, uint32_t max_mtime,
    uint32_t limit, uint32_t offset,
    uint8_t* resp_buf, size_t resp_cap, uint64_t* resp_len_out
) {
    if (!resp_buf || !resp_len_out) return -1;
    *resp_len_out = 0;
    if (40u + scope_len + ext_len + toks_len + content_len > ZRQ_MAX_REQ_BYTES) return -2;
    uint8_t req[ZRQ_MAX_REQ_BYTES];
    req[0] = ZRQ_OP_QUERY_V2;
    req[1] = drive;
    req[2] = flags;
    req[3] = sort_mode;
    zrq_put_u16(req + 4, (uint16_t)(limit > 128 ? 128 : limit));
    zrq_put_u16(req + 6, (uint16_t)(offset > 65000 ? 65000 : offset));
    zrq_put_u16(req + 8, (uint16_t)scope_len);
    zrq_put_u16(req + 10, (uint16_t)ext_len);
    zrq_put_u16(req + 12, (uint16_t)toks_len);
    zrq_put_u16(req + 14, (uint16_t)content_len);
    zrq_put_u64(req + 16, min_size);
    zrq_put_u64(req + 24, max_size);
    zrq_put_u32(req + 32, min_mtime);
    zrq_put_u32(req + 36, max_mtime);
    size_t pos = 40;
    if (scope_len > 0) { memcpy(req + pos, scope, scope_len); pos += scope_len; }
    if (ext_len > 0) { memcpy(req + pos, ext, ext_len); pos += ext_len; }
    if (toks_len > 0) { memcpy(req + pos, toks_tab, toks_len); pos += toks_len; }
    if (content_len > 0) { memcpy(req + pos, content, content_len); pos += content_len; }

    uint32_t rlen = 0;
    int rc = zrq_pipe_transact(req, (uint32_t)pos, resp_buf, (uint32_t)resp_cap, &rlen);
    if (rc != 0) return rc;
    *resp_len_out = rlen;
    return 0;
}

int32_t zrq_find_pipe_preview(
    const char* path, size_t path_len,
    uint8_t* resp_buf, size_t resp_cap, uint64_t* resp_len_out
) {
    if (!path || !resp_buf || !resp_len_out || path_len == 0 || path_len > 1020) return -1;
    *resp_len_out = 0;
    uint8_t req[1032];
    req[0] = ZRQ_OP_PREVIEW;
    req[1] = 0;
    zrq_put_u16(req + 2, (uint16_t)path_len);
    memcpy(req + 4, path, path_len);
    uint32_t rlen = 0;
    int rc = zrq_pipe_transact(req, (uint32_t)(4u + path_len), resp_buf, (uint32_t)resp_cap, &rlen);
    if (rc != 0) return rc;
    *resp_len_out = rlen;
    return 0;
}

int32_t zrq_find_pipe_status_v2(
    uint8_t* resp_buf, size_t resp_cap, uint64_t* resp_len_out
) {
    if (!resp_buf || !resp_len_out) return -1;
    *resp_len_out = 0;
    uint8_t req[1] = { ZRQ_OP_STATUS_V2 };
    uint32_t rlen = 0;
    int rc = zrq_pipe_transact(req, 1, resp_buf, (uint32_t)resp_cap, &rlen);
    if (rc != 0) return rc;
    *resp_len_out = rlen;
    return 0;
}

int32_t zrq_find_pipe_json_api(
    const char* json_req, size_t json_len,
    uint8_t* resp_buf, size_t resp_cap, uint64_t* resp_len_out
) {
    if (!json_req || !resp_buf || !resp_len_out || json_len == 0 || 1u + json_len > ZRQ_MAX_REQ_BYTES) return -1;
    *resp_len_out = 0;
    uint8_t req[ZRQ_MAX_REQ_BYTES];
    req[0] = ZRQ_OP_JSON_API;
    memcpy(req + 1, json_req, json_len);
    uint32_t rlen = 0;
    int rc = zrq_pipe_transact(req, (uint32_t)(1u + json_len), resp_buf, (uint32_t)resp_cap, &rlen);
    if (rc != 0) return rc;
    *resp_len_out = rlen;
    return 0;
}
