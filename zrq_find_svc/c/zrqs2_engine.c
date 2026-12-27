#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _CRT_SECURE_NO_WARNINGS
#include "zrqs2_engine.h"
#include "exclusions.h"
#include "../../wb_native/c/path.h"
#include "zrq_proto.h"
#include <sddl.h>
#include <aclapi.h>
#include <immintrin.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static uint8_t g_s2_lo[256];
static uint32_t g_s2_bit[256];
static int g_s2_init = 0;

// Protected snapshot DACL policy (default: SYSTEM + Administrators ONLY!)
static int g_snap_elevated_only = 1;
static char g_snap_owner_sid[128] = "";

// Process-wide scan helper concurrency gate (prevents concurrent queries multiplying into thread storms)
static HANDLE g_scan_sem = NULL;
static INIT_ONCE g_scan_sem_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_scan_sem_cb(PINIT_ONCE once, PVOID param, PVOID* ctx) {
    (void)once; (void)param; (void)ctx;
    g_scan_sem = CreateSemaphoreA(NULL, 8, 8, NULL);
    return TRUE;
}

static HANDLE get_scan_sem(void) {
    InitOnceExecuteOnce(&g_scan_sem_once, init_scan_sem_cb, NULL, NULL);
    return g_scan_sem;
}

void zrqs2_set_snapshot_security(int elevated_only, const char* owner_sid) {
    g_snap_elevated_only = elevated_only ? 1 : 0;
    if (owner_sid && owner_sid[0]) snprintf(g_snap_owner_sid, sizeof(g_snap_owner_sid), "%s", owner_sid);
    else g_snap_owner_sid[0] = '\0';
}

static int build_snapshot_sd(int elevated_only, const char* owner_sid, PSECURITY_DESCRIPTOR* out_sd) {
    char sddl[256];
    if (elevated_only) {
        // Protected DACL: strips inherited Users ACE! ONLY LocalSystem & Builtin Administrators.
        snprintf(sddl, sizeof(sddl), "D:P(A;OICI;GA;;;SY)(A;OICI;GA;;;BA)");
    } else if (owner_sid && owner_sid[0]) {
        // Standalone non-elevated mode: Protected DACL granting SY, BA, and owning user SID only.
        snprintf(sddl, sizeof(sddl), "D:P(A;OICI;GA;;;SY)(A;OICI;GA;;;BA)(A;OICI;GA;;;%s)", owner_sid);
    } else {
        snprintf(sddl, sizeof(sddl), "D:P(A;OICI;GA;;;SY)(A;OICI;GA;;;BA)(A;OICI;GA;;;OW)");
    }
    *out_sd = NULL;
    return ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl, SDDL_REVISION_1, out_sd, NULL) != 0;
}

static int apply_protected_dacl_to_path(const char* path, PSECURITY_DESCRIPTOR psd) {
    if (!path || !psd) return 0;
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = NULL;
    if (!GetSecurityDescriptorDacl(psd, &present, &dacl, &defaulted) || !present || !dacl) return 0;
    DWORD rc = SetNamedSecurityInfoA(
        (LPSTR)path,
        SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        NULL, NULL, dacl, NULL
    );
    return rc == ERROR_SUCCESS;
}

int zrqs2_ensure_secure_dir(const char* dir_path, int elevated_only, const char* owner_sid) {
    if (!dir_path || !dir_path[0]) return 0;
    PSECURITY_DESCRIPTOR psd = NULL;
    if (!build_snapshot_sd(elevated_only, owner_sid, &psd)) return 0;
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = psd;

    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", dir_path);
    for (char* p = tmp + 3; *p; ++p) {
        if (*p == '\\' || *p == '/') {
            char c = *p; *p = '\0';
            CreateDirectoryA(tmp, NULL);
            *p = c;
        }
    }
    CreateDirectoryA(tmp, &sa);
    DWORD attr = GetFileAttributesA(tmp);
    int ok = (attr != INVALID_FILE_ATTRIBUTES)
        && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0)
        && ((attr & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
        && apply_protected_dacl_to_path(tmp, psd);
    LocalFree(psd);
    return ok;
}

int zrqs2_token_is_usable_impersonation(HANDLE tok) {
    if (!tok || tok == INVALID_HANDLE_VALUE) return 0;
    TOKEN_TYPE tt = TokenPrimary;
    DWORD rl = 0;
    if (!GetTokenInformation(tok, TokenType, &tt, sizeof(tt), &rl) || tt != TokenImpersonation) {
        return 0;
    }
    SECURITY_IMPERSONATION_LEVEL lvl = SecurityAnonymous;
    if (!GetTokenInformation(tok, TokenImpersonationLevel, &lvl, sizeof(lvl), &rl)) {
        return 0;
    }
    return (lvl == SecurityImpersonation || lvl == SecurityDelegation) ? 1 : 0;
}

void zrqs2_init_tables(void) {
    if (g_s2_init) return;
    for (int i = 0; i < 256; ++i) {
        uint8_t lo = (i >= 'A' && i <= 'Z') ? (uint8_t)(i + 32) : (uint8_t)i;
        g_s2_lo[i] = lo;
        uint32_t b = 0;
        if (lo >= 'a' && lo <= 'z') b = (1u << (lo - 'a'));
        else if (lo >= '0' && lo <= '3') b = (1u << 26);
        else if (lo >= '4' && lo <= '6') b = (1u << 27);
        else if (lo >= '7' && lo <= '9') b = (1u << 28);
        else if (lo == '.') b = (1u << 29);
        else if (lo == '_') b = (1u << 30);
        else if (lo == '-' || lo == ' ') b = (1u << 31);
        g_s2_bit[i] = b;
    }
    g_s2_init = 1;
}

uint32_t zrqs2_char_mask(const uint8_t* s, size_t n) {
    uint32_t m = 0;
    for (size_t i = 0; i < n; ++i) m |= g_s2_bit[s[i]];
    return m;
}

static inline uint64_t s2_hash_u64(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

static inline uint64_t s2_hash_bytes(const char* s, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; ++i) {
        h ^= (uint8_t)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static inline int s2_has_lnk_ext(const char* name, size_t n) {
    if (n < 5) return 0;
    return name[n - 4] == '.'
        && g_s2_lo[(uint8_t)name[n - 3]] == 'l'
        && g_s2_lo[(uint8_t)name[n - 2]] == 'n'
        && g_s2_lo[(uint8_t)name[n - 1]] == 'k';
}

static inline uint32_t filetime_to_unix32(FILETIME ft) {
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    if (t < 116444736000000000ULL) return 0;
    uint64_t sec = (t - 116444736000000000ULL) / 10000000ULL;
    return sec > 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)sec;
}

static uint64_t now_unix_sec(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (t >= 116444736000000000ULL) ? ((t - 116444736000000000ULL) / 10000000ULL) : 0;
}

int zrqs2_eq_ci(const uint8_t* a, size_t alen, const uint8_t* b_lo, size_t blen) {
    if (alen != blen) return 0;
    for (size_t i = 0; i < alen; ++i) {
        if (g_s2_lo[a[i]] != b_lo[i]) return 0;
    }
    return 1;
}

int zrqs2_starts_ci(const uint8_t* hay, size_t hlen, const uint8_t* pref_lo, size_t plen) {
    if (plen > hlen) return 0;
    for (size_t i = 0; i < plen; ++i) {
        if (g_s2_lo[hay[i]] != pref_lo[i]) return 0;
    }
    return 1;
}

int zrqs2_contains_ci(const uint8_t* hay, size_t hlen, const uint8_t* needle_lo, size_t nlen) {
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
        for (; i <= last; ++i) if (hay[i] == c0_lo || hay[i] == c0_hi) return 1;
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
            size_t p = i + (size_t)bit;
            size_t j = 1;
            for (; j + 1 < nlen; ++j) if (g_s2_lo[hay[p + j]] != needle_lo[j]) break;
            if (j + 1 >= nlen) return 1;
            mask &= mask - 1;
        }
    }
#endif
    for (; i <= last; ++i) {
        if (hay[i] != c0_lo && hay[i] != c0_hi) continue;
        if (hay[i + nlen - 1] != c1_lo && hay[i + nlen - 1] != c1_hi) continue;
        size_t j = 1;
        for (; j + 1 < nlen; ++j) if (g_s2_lo[hay[i + j]] != needle_lo[j]) break;
        if (j + 1 >= nlen) return 1;
    }
    return 0;
}

int zrqs2_arena_init(Zrqs2Arena* a, size_t cap) {
    a->data = (char*)malloc(cap);
    a->len = 0;
    a->cap = a->data ? cap : 0;
    return a->data != NULL;
}

uint32_t zrqs2_arena_push(Zrqs2Arena* a, const char* s, size_t n) {
    if (a->len + n + 1 > a->cap) {
        size_t ncap = a->cap ? a->cap * 2 : 65536;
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

// ============================================================================
// Internal U64 Map & Base Override Map (for builder & delta overlay)
// ============================================================================

static int u64map_init(Zrqs2U64Map* m, size_t pow2) {
    if (pow2 < 64) pow2 = 64;
    m->slots = (Zrqs2U64Slot*)calloc(pow2, sizeof(Zrqs2U64Slot));
    m->mask = pow2 - 1;
    m->count = 0;
    return m->slots != NULL;
}

static void u64map_free(Zrqs2U64Map* m) {
    free(m->slots);
    m->slots = NULL;
    m->mask = 0;
    m->count = 0;
}

static int u64map_grow(Zrqs2U64Map* m) {
    size_t ncap = (m->mask + 1) * 2;
    Zrqs2U64Slot* ns = (Zrqs2U64Slot*)calloc(ncap, sizeof(Zrqs2U64Slot));
    if (!ns) return 0;
    size_t nmask = ncap - 1;
    for (size_t i = 0; i <= m->mask; ++i) {
        if (m->slots[i].occupied) {
            size_t idx = (size_t)(s2_hash_u64(m->slots[i].key) & nmask);
            while (ns[idx].occupied) idx = (idx + 1) & nmask;
            ns[idx] = m->slots[i];
        }
    }
    free(m->slots);
    m->slots = ns;
    m->mask = nmask;
    return 1;
}

static int u64map_put(Zrqs2U64Map* m, uint64_t key, uint32_t val) {
    if (!m->slots && !u64map_init(m, 256)) return 0;
    if ((m->count + 1) * 10 >= (m->mask + 1) * 7) {
        if (!u64map_grow(m)) return 0;
    }
    size_t idx = (size_t)(s2_hash_u64(key) & m->mask);
    while (m->slots[idx].occupied) {
        if (m->slots[idx].key == key) {
            m->slots[idx].val = val;
            return 1;
        }
        idx = (idx + 1) & m->mask;
    }
    m->slots[idx].key = key;
    m->slots[idx].val = val;
    m->slots[idx].occupied = 1;
    m->count++;
    return 1;
}

static int u64map_get(const Zrqs2U64Map* m, uint64_t key, uint32_t* val_out) {
    if (!m->slots) return 0;
    size_t idx = (size_t)(s2_hash_u64(key) & m->mask);
    while (m->slots[idx].occupied) {
        if (m->slots[idx].key == key) {
            *val_out = m->slots[idx].val;
            return 1;
        }
        idx = (idx + 1) & m->mask;
    }
    return 0;
}

static Zrqs2BaseOverride* ov_find(const Zrqs2Volume* v, uint32_t base_idx) {
    if (!v->overrides || v->ov_count == 0) return NULL;
    size_t idx = (size_t)(s2_hash_u64(base_idx) & v->ov_mask);
    while (v->overrides[idx].base_idx != UINT32_MAX) {
        if (v->overrides[idx].base_idx == base_idx) return &v->overrides[idx];
        idx = (idx + 1) & v->ov_mask;
    }
    return NULL;
}

static Zrqs2BaseOverride* ov_get_or_create(Zrqs2Volume* v, uint32_t base_idx) {
    if (!v->overrides) {
        size_t cap = 64;
        v->overrides = (Zrqs2BaseOverride*)malloc(cap * sizeof(Zrqs2BaseOverride));
        if (!v->overrides) return NULL;
        for (size_t i = 0; i < cap; ++i) v->overrides[i].base_idx = UINT32_MAX;
        v->ov_mask = cap - 1;
        v->ov_count = 0;
    }
    if ((v->ov_count + 1) * 10 >= (v->ov_mask + 1) * 7) {
        size_t ncap = (v->ov_mask + 1) * 2;
        Zrqs2BaseOverride* no = (Zrqs2BaseOverride*)malloc(ncap * sizeof(Zrqs2BaseOverride));
        if (!no) return NULL;
        for (size_t i = 0; i < ncap; ++i) no[i].base_idx = UINT32_MAX;
        size_t nmask = ncap - 1;
        for (size_t i = 0; i <= v->ov_mask; ++i) {
            if (v->overrides[i].base_idx != UINT32_MAX) {
                size_t ni = (size_t)(s2_hash_u64(v->overrides[i].base_idx) & nmask);
                while (no[ni].base_idx != UINT32_MAX) ni = (ni + 1) & nmask;
                no[ni] = v->overrides[i];
            }
        }
        free(v->overrides);
        v->overrides = no;
        v->ov_mask = nmask;
    }
    size_t idx = (size_t)(s2_hash_u64(base_idx) & v->ov_mask);
    while (v->overrides[idx].base_idx != UINT32_MAX) {
        if (v->overrides[idx].base_idx == base_idx) return &v->overrides[idx];
        idx = (idx + 1) & v->ov_mask;
    }
    Zrqs2BaseOverride* slot = &v->overrides[idx];
    memset(slot, 0, sizeof(*slot));
    slot->base_idx = base_idx;
    slot->alive = 1;
    v->ov_count++;
    return slot;
}

static inline int is_base_tombstoned(const Zrqs2Volume* v, uint32_t base_idx) {
    if (!v->tombstones || (base_idx >> 3) >= v->tombstone_bytes) return 0;
    return (v->tombstones[base_idx >> 3] >> (base_idx & 7)) & 1;
}

static inline void set_base_tombstone(Zrqs2Volume* v, uint32_t base_idx) {
    if (v->tombstones && (base_idx >> 3) < v->tombstone_bytes) {
        v->tombstones[base_idx >> 3] |= (uint8_t)(1u << (base_idx & 7));
    }
}

static uint32_t base_frn_lookup(const Zrqs2Volume* v, uint64_t frn) {
    if (!v->base.hdr || !v->base.frn_sorted || v->base.hdr->frn_count == 0) return UINT32_MAX;
    if (frn > 0xFFFFFFFFULL) return UINT32_MAX;
    uint32_t key = (uint32_t)frn;
    uint32_t lo = 0, hi = v->base.hdr->frn_count;
    const Zrqs2FrnPair* arr = v->base.frn_sorted;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t mv = arr[mid].frn_lo;
        if (mv < key) lo = mid + 1;
        else if (mv > key) hi = mid;
        else return arr[mid].node_idx;
    }
    return UINT32_MAX;
}

static uint64_t base_node_size_raw(const Zrqs2Mapped* m, uint32_t base_idx) {
    uint32_t s32 = m->size_u32[base_idx];
    if (s32 != 0xFFFFFFFFu) return (uint64_t)s32;
    uint32_t lo = 0, hi = m->hdr->big_size_count;
    const Zrqs2BigSize* bs = m->big_sizes;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (bs[mid].node_idx < base_idx) lo = mid + 1;
        else if (bs[mid].node_idx > base_idx) hi = mid;
        else return bs[mid].size;
    }
    return 0;
}

uint64_t zrqs2_node_size(const Zrqs2Volume* v, uint32_t node_idx) {
    if (node_idx == UINT32_MAX) return 0;
    if (node_idx & ZRQS2_DELTA_BIT) {
        uint32_t di = node_idx & ~ZRQS2_DELTA_BIT;
        return di < v->delta_len ? v->delta_nodes[di].size : 0;
    }
    const Zrqs2BaseOverride* ov = ov_find(v, node_idx);
    if (ov && ov->has_meta) return ov->new_size;
    if (!v->base.hdr || node_idx >= v->base.hdr->node_count) return 0;
    return base_node_size_raw(&v->base, node_idx);
}

uint32_t zrqs2_node_mtime(const Zrqs2Volume* v, uint32_t node_idx) {
    if (node_idx == UINT32_MAX) return 0;
    if (node_idx & ZRQS2_DELTA_BIT) {
        uint32_t di = node_idx & ~ZRQS2_DELTA_BIT;
        return di < v->delta_len ? v->delta_nodes[di].mtime : 0;
    }
    const Zrqs2BaseOverride* ov = ov_find(v, node_idx);
    if (ov && ov->has_meta) return ov->new_mtime;
    if (!v->base.hdr || node_idx >= v->base.hdr->node_count) return 0;
    return v->base.mtime_u32[node_idx];
}

static uint32_t node_parent_of(const Zrqs2Volume* v, uint32_t node_idx) {
    if (node_idx == UINT32_MAX) return UINT32_MAX;
    if (node_idx & ZRQS2_DELTA_BIT) {
        uint32_t di = node_idx & ~ZRQS2_DELTA_BIT;
        return di < v->delta_len ? v->delta_nodes[di].parent_idx : UINT32_MAX;
    }
    const Zrqs2BaseOverride* ov = ov_find(v, node_idx);
    if (ov && ov->has_parent) return ov->new_parent_idx;
    if (!v->base.hdr || node_idx >= v->base.hdr->node_count) return UINT32_MAX;
    return v->base.parent_idx[node_idx];
}

static const char* node_name_of(const Zrqs2Volume* v, uint32_t node_idx, size_t* len_out) {
    *len_out = 0;
    if (node_idx == UINT32_MAX) return "";
    if (node_idx & ZRQS2_DELTA_BIT) {
        uint32_t di = node_idx & ~ZRQS2_DELTA_BIT;
        if (di >= v->delta_len) return "";
        *len_out = v->delta_nodes[di].name_len;
        return v->delta_arena.data + v->delta_nodes[di].name_off;
    }
    const Zrqs2BaseOverride* ov = ov_find(v, node_idx);
    if (ov && ov->has_name) {
        *len_out = ov->new_name_len;
        return v->delta_arena.data + ov->new_name_off;
    }
    if (!v->base.hdr || node_idx >= v->base.hdr->node_count) return "";
    uint32_t nid = v->base.name_flags[node_idx] & ZRQS2_NF_NAME_MASK;
    uint32_t o0 = v->base.name_off[nid];
    uint32_t o1 = v->base.name_off[nid + 1];
    *len_out = (size_t)(o1 - o0);
    return v->base.name_bytes + o0;
}

static int node_is_dir_of(const Zrqs2Volume* v, uint32_t node_idx) {
    if (node_idx == UINT32_MAX) return 1;
    if (node_idx & ZRQS2_DELTA_BIT) {
        uint32_t di = node_idx & ~ZRQS2_DELTA_BIT;
        return di < v->delta_len && (v->delta_nodes[di].flags & 1u) != 0;
    }
    if (!v->base.hdr || node_idx >= v->base.hdr->node_count) return 0;
    return (v->base.name_flags[node_idx] & ZRQS2_NF_IS_DIR) != 0;
}

static int node_is_alive_of(const Zrqs2Volume* v, uint32_t node_idx) {
    if (node_idx == UINT32_MAX) return 1;
    if (node_idx & ZRQS2_DELTA_BIT) {
        uint32_t di = node_idx & ~ZRQS2_DELTA_BIT;
        return di < v->delta_len && (v->delta_nodes[di].flags & 2u) != 0;
    }
    if (!v->base.hdr || node_idx >= v->base.hdr->node_count) return 0;
    const Zrqs2BaseOverride* ov = ov_find(v, node_idx);
    if (ov) return ov->alive != 0;
    return !is_base_tombstoned(v, node_idx);
}

size_t zrqs2_build_path(const Zrqs2Volume* v, uint32_t node_idx, char* out, size_t cap) {
    if (cap < 8) return 0;
    uint32_t chain[160];
    int depth = 0;
    uint32_t cur = node_idx;
    while (cur != UINT32_MAX && depth < 158) {
        chain[depth++] = cur;
        uint32_t next = node_parent_of(v, cur);
        if (next == cur) break;
        cur = next;
    }
    size_t pos = 0;
    if (v->root_prefix[0] != '\0') {
        size_t rlen = strlen(v->root_prefix);
        if (rlen + 2 >= cap) return 0;
        memcpy(out, v->root_prefix, rlen);
        pos = rlen;
        if (pos > 0 && out[pos - 1] != '\\') out[pos++] = '\\';
    } else {
        out[pos++] = v->drive;
        out[pos++] = ':';
        out[pos++] = '\\';
    }
    for (int d = depth - 1; d >= 0; --d) {
        size_t nlen = 0;
        const char* nm = node_name_of(v, chain[d], &nlen);
        if (pos + nlen + 2 >= cap) return 0;
        memcpy(out + pos, nm, nlen);
        pos += nlen;
        if (d > 0) out[pos++] = '\\';
    }
    out[pos] = '\0';
    return pos;
}

// ============================================================================
// ZRQS2 Compact Interned Snapshot Writer (Zero Dead Nodes, 64-Byte Aligned)
// ============================================================================

typedef struct {
    uint64_t hash;
    uint32_t name_id; // +1 (0 = empty)
} NameHashSlot;

static int cmp_frn_pair(const void* a, const void* b) {
    uint32_t fa = ((const Zrqs2FrnPair*)a)->frn_lo;
    uint32_t fb = ((const Zrqs2FrnPair*)b)->frn_lo;
    return (fa > fb) - (fa < fb);
}

static inline uint64_t align64(uint64_t x) {
    return (x + 63ULL) & ~63ULL;
}

static int write_all_file(HANDLE hf, const void* buf, size_t len) {
    const uint8_t* p = (const uint8_t*)buf;
    size_t sent = 0;
    while (sent < len) {
        DWORD chunk = (len - sent) > (32u * 1024u * 1024u) ? (32u * 1024u * 1024u) : (DWORD)(len - sent);
        DWORD bw = 0;
        if (!WriteFile(hf, p + sent, chunk, &bw, NULL) || bw == 0) return 0;
        sent += bw;
    }
    return 1;
}

static int write_pad_to(HANDLE hf, uint64_t* cur_pos, uint64_t target) {
    static const uint8_t zeros[64] = {0};
    while (*cur_pos < target) {
        size_t n = (target - *cur_pos) > 64 ? 64 : (size_t)(target - *cur_pos);
        if (!write_all_file(hf, zeros, n)) return 0;
        *cur_pos += n;
    }
    return 1;
}

int zrqs2_write_snapshot(
    const char* snap_path,
    char drive,
    uint8_t mode,
    uint64_t journal_id,
    int64_t saved_usn,
    Zrqs2StageNode* stage_nodes,
    size_t stage_len,
    const char* stage_arena,
    int prune_ntfs_root
) {
    zrqs2_init_tables();
    if (!snap_path) return 0;

    // 1. Build FRN -> stage_idx map & resolve parent links + prune dead/orphan/NTFS-$ subtrees
    size_t map_cap = 256;
    while (map_cap < stage_len * 2 && map_cap < (1ULL << 25)) map_cap *= 2;
    Zrqs2U64Map frn_map = {0};
    if (!u64map_init(&frn_map, map_cap)) return 0;
    for (size_t i = 0; i < stage_len; ++i) {
        if (stage_nodes[i].flags & 2u) {
            u64map_put(&frn_map, stage_nodes[i].frn, (uint32_t)i);
        }
    }

    uint32_t* stage_parent = (uint32_t*)malloc((stage_len ? stage_len : 1) * sizeof(uint32_t));
    uint8_t* reach = (uint8_t*)calloc(stage_len ? stage_len : 1, 1);
    if (!stage_parent || !reach) {
        free(stage_parent); free(reach); u64map_free(&frn_map);
        return 0;
    }

    for (size_t i = 0; i < stage_len; ++i) {
        stage_parent[i] = UINT32_MAX;
        if ((stage_nodes[i].flags & 2u) == 0) continue;
        uint64_t pf = stage_nodes[i].parent_frn;
        int is_root = prune_ntfs_root ? (pf == 5ULL) : (pf == 0ULL || pf == UINT64_MAX);
        if (is_root) {
            if (prune_ntfs_root) {
                const char* nm = stage_arena + stage_nodes[i].name_off;
                if (stage_nodes[i].name_len > 0 && nm[0] == '$') {
                    stage_nodes[i].flags &= ~2u;
                    continue;
                }
                if (stage_nodes[i].name_len == 25 && _stricmp(nm, "System Volume Information") == 0) {
                    stage_nodes[i].flags &= ~2u;
                    continue;
                }
            }
            stage_parent[i] = UINT32_MAX;
        } else {
            uint32_t pi = UINT32_MAX;
            if (!u64map_get(&frn_map, pf, &pi) || pi == (uint32_t)i) {
                stage_nodes[i].flags &= ~2u;
            } else {
                stage_parent[i] = pi;
            }
        }
    }
    u64map_free(&frn_map);

    // Memoized ancestor reachability prune
    uint32_t chain[160];
    for (size_t i = 0; i < stage_len; ++i) {
        if (reach[i] != 0) continue;
        int depth = 0;
        uint32_t cur = (uint32_t)i;
        uint8_t verdict = 1;
        while (cur != UINT32_MAX) {
            if (reach[cur] != 0) { verdict = reach[cur]; break; }
            if ((stage_nodes[cur].flags & 2u) == 0 || depth >= 150) { verdict = 2; break; }
            chain[depth++] = cur;
            cur = stage_parent[cur];
        }
        for (int d = 0; d < depth; ++d) {
            reach[chain[d]] = verdict;
            if (verdict != 1) stage_nodes[chain[d]].flags &= ~2u;
        }
    }
    free(reach);

    // 2. Assign dense compacted node_idx 0..N-1 to ALIVE nodes ONLY
    uint32_t* stage_to_dense = (uint32_t*)malloc((stage_len ? stage_len : 1) * sizeof(uint32_t));
    if (!stage_to_dense) { free(stage_parent); return 0; }
    uint32_t N = 0;
    for (size_t i = 0; i < stage_len; ++i) {
        if (stage_nodes[i].flags & 2u) {
            stage_to_dense[i] = N++;
        } else {
            stage_to_dense[i] = UINT32_MAX;
        }
    }

    // 3. Allocate compact columnar arrays + unique basename interning hash table
    size_t n_alloc = N ? N : 1;
    uint32_t* parent_idx = (uint32_t*)malloc(n_alloc * sizeof(uint32_t));
    uint32_t* name_flags = (uint32_t*)malloc(n_alloc * sizeof(uint32_t));
    uint32_t* size_u32   = (uint32_t*)malloc(n_alloc * sizeof(uint32_t));
    uint32_t* mtime_u32  = (uint32_t*)malloc(n_alloc * sizeof(uint32_t));

    size_t big_cap = 64, big_cnt = 0;
    Zrqs2BigSize* big_sizes = (Zrqs2BigSize*)malloc(big_cap * sizeof(Zrqs2BigSize));
    Zrqs2FrnPair* frn_pairs = (Zrqs2FrnPair*)malloc(n_alloc * sizeof(Zrqs2FrnPair));
    uint32_t frn_cnt = 0;

    size_t u_cap = N < 1024 ? 1024 : (N / 2 + 1024);
    uint32_t U = 0;
    uint32_t* name_off  = (uint32_t*)malloc((u_cap + 1) * sizeof(uint32_t));
    uint32_t* char_mask = (uint32_t*)malloc(u_cap * sizeof(uint32_t));
    uint32_t* post_cnt  = (uint32_t*)calloc(u_cap, sizeof(uint32_t));
    size_t nb_cap = N < 4096 ? 65536 : ((size_t)N * 12);
    char* name_bytes = (char*)malloc(nb_cap);
    size_t nb_len = 0;

    size_t nh_cap = 2048;
    while (nh_cap < u_cap * 2 && nh_cap < (1ULL << 25)) nh_cap *= 2;
    NameHashSlot* nh_slots = (NameHashSlot*)calloc(nh_cap, sizeof(NameHashSlot));
    size_t nh_mask = nh_cap - 1;

    if (!parent_idx || !name_flags || !size_u32 || !mtime_u32 || !big_sizes || !frn_pairs
        || !name_off || !char_mask || !post_cnt || !name_bytes || !nh_slots) {
        free(stage_parent); free(stage_to_dense);
        free(parent_idx); free(name_flags); free(size_u32); free(mtime_u32);
        free(big_sizes); free(frn_pairs); free(name_off); free(char_mask);
        free(post_cnt); free(name_bytes); free(nh_slots);
        return 0;
    }

    uint64_t total_files = 0, total_dirs = 0, total_bytes = 0;
    int mem_ok = 1;

    for (size_t i = 0; i < stage_len && mem_ok; ++i) {
        uint32_t di = stage_to_dense[i];
        if (di == UINT32_MAX) continue;
        const Zrqs2StageNode* sn = &stage_nodes[i];
        uint32_t sp = stage_parent[i];
        parent_idx[di] = (sp == UINT32_MAX) ? UINT32_MAX : stage_to_dense[sp];

        // Intern basename into unique dictionary (0..U-1)
        const char* nm = stage_arena + sn->name_off;
        size_t nlen = sn->name_len;
        uint64_t h = s2_hash_bytes(nm, nlen);
        if ((U + 1) * 10 >= (nh_mask + 1) * 7) {
            size_t new_cap = (nh_mask + 1) * 2;
            NameHashSlot* ns = (NameHashSlot*)calloc(new_cap, sizeof(NameHashSlot));
            if (!ns) { mem_ok = 0; break; }
            size_t new_mask = new_cap - 1;
            for (size_t s = 0; s <= nh_mask; ++s) {
                if (nh_slots[s].name_id != 0) {
                    size_t p = (size_t)(nh_slots[s].hash & new_mask);
                    while (ns[p].name_id != 0) p = (p + 1) & new_mask;
                    ns[p] = nh_slots[s];
                }
            }
            free(nh_slots);
            nh_slots = ns;
            nh_mask = new_mask;
        }

        size_t slot = (size_t)(h & nh_mask);
        uint32_t nid = UINT32_MAX;
        while (nh_slots[slot].name_id != 0) {
            if (nh_slots[slot].hash == h) {
                uint32_t cand = nh_slots[slot].name_id - 1;
                uint32_t o0 = name_off[cand];
                uint32_t o1 = name_off[cand + 1];
                if ((size_t)(o1 - o0) == nlen && memcmp(name_bytes + o0, nm, nlen) == 0) {
                    nid = cand;
                    break;
                }
            }
            slot = (slot + 1) & nh_mask;
        }

        if (nid == UINT32_MAX) {
            if (U >= u_cap) {
                size_t nu = u_cap * 2;
                uint32_t* no2 = (uint32_t*)realloc(name_off, (nu + 1) * sizeof(uint32_t));
                uint32_t* cm2 = (uint32_t*)realloc(char_mask, nu * sizeof(uint32_t));
                uint32_t* pc2 = (uint32_t*)realloc(post_cnt, nu * sizeof(uint32_t));
                if (!no2 || !cm2 || !pc2) { mem_ok = 0; break; }
                memset(pc2 + u_cap, 0, (nu - u_cap) * sizeof(uint32_t));
                name_off = no2; char_mask = cm2; post_cnt = pc2; u_cap = nu;
            }
            if (nb_len + nlen > nb_cap) {
                size_t nbc = nb_cap * 2;
                while (nbc < nb_len + nlen) nbc *= 2;
                char* nb2 = (char*)realloc(name_bytes, nbc);
                if (!nb2) { mem_ok = 0; break; }
                name_bytes = nb2; nb_cap = nbc;
            }
            nid = U++;
            name_off[nid] = (uint32_t)nb_len;
            memcpy(name_bytes + nb_len, nm, nlen);
            nb_len += nlen;
            name_off[nid + 1] = (uint32_t)nb_len;
            char_mask[nid] = zrqs2_char_mask((const uint8_t*)nm, nlen);
            nh_slots[slot].hash = h;
            nh_slots[slot].name_id = nid + 1;
        }
        post_cnt[nid]++;

        uint32_t nf = (nid & ZRQS2_NF_NAME_MASK);
        int is_dir = (sn->flags & 1u) != 0;
        if (is_dir) {
            nf |= ZRQS2_NF_IS_DIR;
            total_dirs++;
            size_u32[di] = 0;
        } else {
            if (sn->flags & 4u) nf |= ZRQS2_NF_IS_LNK;
            total_files++;
            total_bytes += sn->size;
            if (sn->size < 0xFFFFFFFFULL) {
                size_u32[di] = (uint32_t)sn->size;
            } else {
                size_u32[di] = 0xFFFFFFFFu;
                if (big_cnt == big_cap) {
                    size_t nbc = big_cap * 2;
                    Zrqs2BigSize* bs2 = (Zrqs2BigSize*)realloc(big_sizes, nbc * sizeof(Zrqs2BigSize));
                    if (!bs2) { mem_ok = 0; break; }
                    big_sizes = bs2; big_cap = nbc;
                }
                big_sizes[big_cnt].node_idx = di;
                big_sizes[big_cnt].pad = 0;
                big_sizes[big_cnt].size = sn->size;
                big_cnt++;
            }
        }
        if (sn->flags & 8u) nf |= ZRQS2_NF_HIDDEN;
        name_flags[di] = nf;
        mtime_u32[di] = sn->mtime;

        if (sn->frn != 0 && sn->frn <= 0xFFFFFFFFULL) {
            frn_pairs[frn_cnt].frn_lo = (uint32_t)sn->frn;
            frn_pairs[frn_cnt].node_idx = di;
            frn_cnt++;
        }
    }

    free(nh_slots);
    free(stage_parent);
    free(stage_to_dense);
    if (!mem_ok) {
        free(parent_idx); free(name_flags); free(size_u32); free(mtime_u32);
        free(big_sizes); free(frn_pairs); free(name_off); free(char_mask);
        free(post_cnt); free(name_bytes);
        return 0;
    }

    if (U == 0) name_off[0] = 0;
    if (frn_cnt > 1) qsort(frn_pairs, frn_cnt, sizeof(Zrqs2FrnPair), cmp_frn_pair);

    // 4. Build CSR posting list: post_off[U+1], post_nodes[N]
    uint32_t* post_off = (uint32_t*)malloc((U + 1) * sizeof(uint32_t));
    uint32_t* post_nodes = (uint32_t*)malloc(n_alloc * sizeof(uint32_t));
    uint32_t* post_cur = (uint32_t*)malloc((U ? U : 1) * sizeof(uint32_t));
    if (!post_off || !post_nodes || !post_cur) {
        free(post_off); free(post_nodes); free(post_cur);
        free(parent_idx); free(name_flags); free(size_u32); free(mtime_u32);
        free(big_sizes); free(frn_pairs); free(name_off); free(char_mask);
        free(post_cnt); free(name_bytes);
        return 0;
    }
    uint32_t acc = 0;
    for (uint32_t u = 0; u < U; ++u) {
        post_off[u] = acc;
        post_cur[u] = acc;
        acc += post_cnt[u];
    }
    post_off[U] = acc;
    free(post_cnt);

    for (uint32_t di = 0; di < N; ++di) {
        uint32_t nid = name_flags[di] & ZRQS2_NF_NAME_MASK;
        post_nodes[post_cur[nid]++] = di;
    }
    free(post_cur);

    // 5. Compute exact 64-byte aligned file layout & stream atomically to <snap_path>.tmp
    Zrqs2Header hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, "ZRQS2\0\0\0", 8);
    hdr.version = ZRQS2_VERSION;
    hdr.drive = (uint8_t)drive;
    hdr.mode = mode;
    hdr.journal_id = journal_id;
    hdr.saved_usn = saved_usn;
    hdr.created_unix = now_unix_sec();
    hdr.node_count = N;
    hdr.unique_names = U;
    hdr.big_size_count = (uint32_t)big_cnt;
    hdr.frn_count = frn_cnt;
    hdr.name_bytes_len = nb_len;
    hdr.total_files = total_files;
    hdr.total_dirs = total_dirs;
    hdr.total_bytes = total_bytes;

    uint64_t off = align64(sizeof(Zrqs2Header));
    hdr.off_char_mask  = off; off = align64(off + (uint64_t)U * sizeof(uint32_t));
    hdr.off_name_off   = off; off = align64(off + (uint64_t)(U + 1) * sizeof(uint32_t));
    hdr.off_name_bytes = off; off = align64(off + nb_len);
    hdr.off_post_off   = off; off = align64(off + (uint64_t)(U + 1) * sizeof(uint32_t));
    hdr.off_post_nodes = off; off = align64(off + (uint64_t)N * sizeof(uint32_t));
    hdr.off_parent_idx = off; off = align64(off + (uint64_t)N * sizeof(uint32_t));
    hdr.off_name_flags = off; off = align64(off + (uint64_t)N * sizeof(uint32_t));
    hdr.off_size_u32   = off; off = align64(off + (uint64_t)N * sizeof(uint32_t));
    hdr.off_mtime_u32  = off; off = align64(off + (uint64_t)N * sizeof(uint32_t));
    hdr.off_big_sizes  = off; off = align64(off + (uint64_t)big_cnt * sizeof(Zrqs2BigSize));
    hdr.off_frn_sorted = off; off = align64(off + (uint64_t)frn_cnt * sizeof(Zrqs2FrnPair));
    hdr.total_file_bytes = off;

    char tmp_path[560];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", snap_path);
    PSECURITY_DESCRIPTOR snap_sd = NULL;
    SECURITY_ATTRIBUTES snap_sa;
    memset(&snap_sa, 0, sizeof(snap_sa));
    snap_sa.nLength = sizeof(snap_sa);
    if (!build_snapshot_sd(g_snap_elevated_only, g_snap_owner_sid, &snap_sd)) {
        free(post_off); free(post_nodes);
        free(parent_idx); free(name_flags); free(size_u32); free(mtime_u32);
        free(big_sizes); free(frn_pairs); free(name_off); free(char_mask); free(name_bytes);
        return 0;
    }
    snap_sa.lpSecurityDescriptor = snap_sd;
    // Create snapshot born with Protected DACL (no TOCTOU window where ordinary users can read it!)
    HANDLE hf = CreateFileA(tmp_path, GENERIC_WRITE | WRITE_DAC, 0, &snap_sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    int w_ok = (hf != INVALID_HANDLE_VALUE);
    if (w_ok) {
        if (!apply_protected_dacl_to_path(tmp_path, snap_sd)) w_ok = 0;
    }
    uint64_t cur = 0;
    if (w_ok) {
        w_ok = write_all_file(hf, &hdr, sizeof(hdr)); cur += sizeof(hdr);
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.off_char_mask);
        if (w_ok && U > 0) { w_ok = write_all_file(hf, char_mask, (size_t)U * sizeof(uint32_t)); cur += (uint64_t)U * sizeof(uint32_t); }
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.off_name_off);
        if (w_ok) { w_ok = write_all_file(hf, name_off, (size_t)(U + 1) * sizeof(uint32_t)); cur += (uint64_t)(U + 1) * sizeof(uint32_t); }
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.off_name_bytes);
        if (w_ok && nb_len > 0) { w_ok = write_all_file(hf, name_bytes, nb_len); cur += nb_len; }
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.off_post_off);
        if (w_ok) { w_ok = write_all_file(hf, post_off, (size_t)(U + 1) * sizeof(uint32_t)); cur += (uint64_t)(U + 1) * sizeof(uint32_t); }
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.off_post_nodes);
        if (w_ok && N > 0) { w_ok = write_all_file(hf, post_nodes, (size_t)N * sizeof(uint32_t)); cur += (uint64_t)N * sizeof(uint32_t); }
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.off_parent_idx);
        if (w_ok && N > 0) { w_ok = write_all_file(hf, parent_idx, (size_t)N * sizeof(uint32_t)); cur += (uint64_t)N * sizeof(uint32_t); }
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.off_name_flags);
        if (w_ok && N > 0) { w_ok = write_all_file(hf, name_flags, (size_t)N * sizeof(uint32_t)); cur += (uint64_t)N * sizeof(uint32_t); }
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.off_size_u32);
        if (w_ok && N > 0) { w_ok = write_all_file(hf, size_u32, (size_t)N * sizeof(uint32_t)); cur += (uint64_t)N * sizeof(uint32_t); }
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.off_mtime_u32);
        if (w_ok && N > 0) { w_ok = write_all_file(hf, mtime_u32, (size_t)N * sizeof(uint32_t)); cur += (uint64_t)N * sizeof(uint32_t); }
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.off_big_sizes);
        if (w_ok && big_cnt > 0) { w_ok = write_all_file(hf, big_sizes, big_cnt * sizeof(Zrqs2BigSize)); cur += (uint64_t)big_cnt * sizeof(Zrqs2BigSize); }
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.off_frn_sorted);
        if (w_ok && frn_cnt > 0) { w_ok = write_all_file(hf, frn_pairs, (size_t)frn_cnt * sizeof(Zrqs2FrnPair)); cur += (uint64_t)frn_cnt * sizeof(Zrqs2FrnPair); }
        if (w_ok) w_ok = write_pad_to(hf, &cur, hdr.total_file_bytes);
        CloseHandle(hf);
    }

    free(post_off); free(post_nodes);
    free(parent_idx); free(name_flags); free(size_u32); free(mtime_u32);
    free(big_sizes); free(frn_pairs); free(name_off); free(char_mask); free(name_bytes);

    if (!w_ok) {
        DeleteFileA(tmp_path);
        LocalFree(snap_sd);
        return 0;
    }
    if (!MoveFileExA(tmp_path, snap_path, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileA(tmp_path);
        LocalFree(snap_sd);
        return 0;
    }
    int acl_ok = apply_protected_dacl_to_path(snap_path, snap_sd);
    LocalFree(snap_sd);
    if (!acl_ok) {
        DeleteFileA(snap_path);
        return 0;
    }
    return 1;
}

// ============================================================================
// ZRQS2 File-Backed Read-Only Mmap Loader & Unmapper
// ============================================================================

static void unmap_base_only(Zrqs2Mapped* m) {
    if (m->view) UnmapViewOfFile(m->view);
    if (m->h_map) CloseHandle(m->h_map);
    if (m->h_file && m->h_file != INVALID_HANDLE_VALUE) CloseHandle(m->h_file);
    memset(m, 0, sizeof(*m));
}

static void clear_delta_only(Zrqs2Volume* v) {
    free(v->tombstones); v->tombstones = NULL; v->tombstone_bytes = 0;
    free(v->delta_nodes); v->delta_nodes = NULL; v->delta_len = 0; v->delta_cap = 0;
    free(v->delta_arena.data); v->delta_arena.data = NULL; v->delta_arena.len = 0; v->delta_arena.cap = 0;
    free(v->overrides); v->overrides = NULL; v->ov_mask = 0; v->ov_count = 0;
    u64map_free(&v->delta_frn_map);
}

void zrqs2_unmap_volume(Zrqs2Volume* v) {
    unmap_base_only(&v->base);
    clear_delta_only(v);
    v->loaded = 0;
}

int zrqs2_map_snapshot(Zrqs2Volume* v, const char* snap_path) {
    zrqs2_init_tables();
    // Refuse reparse points / symlinks on snapshot files
    HANDLE hf = CreateFileA(snap_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    BY_HANDLE_FILE_INFORMATION bhfi;
    if (!GetFileInformationByHandle(hf, &bhfi) || (bhfi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        CloseHandle(hf);
        return 0;
    }
    if (g_snap_elevated_only) {
        // In elevated/service mode, refuse to map any snapshot not owned by LocalSystem or Builtin Administrators!
        PSID owner_sid = NULL;
        PSECURITY_DESCRIPTOR fsd = NULL;
        int owner_ok = 0;
        if (GetSecurityInfo(hf, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner_sid, NULL, NULL, NULL, &fsd) == ERROR_SUCCESS && owner_sid) {
            if (IsWellKnownSid(owner_sid, WinLocalSystemSid) || IsWellKnownSid(owner_sid, WinBuiltinAdministratorsSid)) {
                owner_ok = 1;
            }
        }
        if (fsd) LocalFree(fsd);
        if (!owner_ok) { CloseHandle(hf); return 0; }
    }
    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart < (LONGLONG)sizeof(Zrqs2Header)) {
        CloseHandle(hf);
        return 0;
    }
    HANDLE hm = CreateFileMappingA(hf, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!hm) { CloseHandle(hf); return 0; }
    const uint8_t* view = (const uint8_t*)MapViewOfFile(hm, FILE_MAP_READ, 0, 0, 0);
    if (!view) { CloseHandle(hm); CloseHandle(hf); return 0; }

    size_t bytes = (size_t)fsz.QuadPart;
    const Zrqs2Header* h = (const Zrqs2Header*)view;
    if (memcmp(h->magic, "ZRQS2\0\0\0", 8) != 0
        || h->version != ZRQS2_VERSION
        || h->total_file_bytes != (uint64_t)bytes
        || h->off_frn_sorted + (uint64_t)h->frn_count * sizeof(Zrqs2FrnPair) > (uint64_t)bytes
        || h->off_mtime_u32 + (uint64_t)h->node_count * sizeof(uint32_t) > (uint64_t)bytes
        || h->off_name_bytes + h->name_bytes_len > (uint64_t)bytes) {
        UnmapViewOfFile(view); CloseHandle(hm); CloseHandle(hf);
        return 0;
    }

    unmap_base_only(&v->base);
    clear_delta_only(v);

    v->base.h_file = hf;
    v->base.h_map = hm;
    v->base.view = view;
    v->base.view_bytes = bytes;
    v->base.hdr = h;
    v->base.char_mask  = (const uint32_t*)(view + h->off_char_mask);
    v->base.name_off   = (const uint32_t*)(view + h->off_name_off);
    v->base.name_bytes = (const char*)(view + h->off_name_bytes);
    v->base.post_off   = (const uint32_t*)(view + h->off_post_off);
    v->base.post_nodes = (const uint32_t*)(view + h->off_post_nodes);
    v->base.parent_idx = (const uint32_t*)(view + h->off_parent_idx);
    v->base.name_flags = (const uint32_t*)(view + h->off_name_flags);
    v->base.size_u32   = (const uint32_t*)(view + h->off_size_u32);
    v->base.mtime_u32  = (const uint32_t*)(view + h->off_mtime_u32);
    v->base.big_sizes  = (const Zrqs2BigSize*)(view + h->off_big_sizes);
    v->base.frn_sorted = (const Zrqs2FrnPair*)(view + h->off_frn_sorted);

    v->tombstone_bytes = ((size_t)h->node_count + 7) / 8;
    if (v->tombstone_bytes > 0) {
        v->tombstones = (uint8_t*)calloc(v->tombstone_bytes, 1);
        if (!v->tombstones) { zrqs2_unmap_volume(v); return 0; }
    }
    snprintf(v->snapshot_path, sizeof(v->snapshot_path), "%s", snap_path);
    v->mode = h->mode;
    v->journal_id = h->journal_id;
    v->next_usn = h->saved_usn;
    v->files_count = h->total_files;
    v->dirs_count = h->total_dirs;
    v->total_bytes = h->total_bytes;
    v->needs_compact = 0;
    v->loaded = 1;
    return 1;
}

uint64_t zrqs2_volume_private_bytes(const Zrqs2Volume* v) {
    uint64_t b = v->tombstone_bytes;
    b += v->delta_cap * sizeof(Zrqs2DeltaNode);
    b += v->delta_arena.cap;
    if (v->overrides) b += (v->ov_mask + 1) * sizeof(Zrqs2BaseOverride);
    if (v->delta_frn_map.slots) b += (v->delta_frn_map.mask + 1) * sizeof(Zrqs2U64Slot);
    return b;
}

uint64_t zrqs2_volume_mapped_bytes(const Zrqs2Volume* v) {
    return (uint64_t)v->base.view_bytes;
}

// ============================================================================
// Directory-Walk Builder (ReFS V:, Removable Drives, Unprivileged Tests)
// ============================================================================

typedef struct {
    Zrqs2StageNode* nodes;
    size_t len;
    size_t cap;
    Zrqs2Arena arena;
    uint64_t next_syn_frn;
} WalkBuilder;

static uint32_t walk_push(WalkBuilder* wb, uint64_t parent_frn, const char* name, size_t nlen, uint8_t is_dir, uint64_t size, uint32_t mtime, uint64_t* out_frn) {
    if (wb->len == wb->cap) {
        size_t nc = wb->cap ? wb->cap * 2 : 32768;
        Zrqs2StageNode* nn = (Zrqs2StageNode*)realloc(wb->nodes, nc * sizeof(Zrqs2StageNode));
        if (!nn) return UINT32_MAX;
        wb->nodes = nn;
        wb->cap = nc;
    }
    uint32_t noff = zrqs2_arena_push(&wb->arena, name, nlen);
    if (noff == UINT32_MAX) return UINT32_MAX;
    uint64_t frn = wb->next_syn_frn++;
    uint32_t idx = (uint32_t)wb->len++;
    Zrqs2StageNode* sn = &wb->nodes[idx];
    sn->frn = frn;
    sn->parent_frn = parent_frn;
    sn->size = is_dir ? 0 : size;
    sn->mtime = mtime;
    sn->name_off = noff;
    sn->name_len = (uint16_t)nlen;
    sn->flags = 2u | (is_dir ? 1u : 0u) | (!is_dir && s2_has_lnk_ext(name, nlen) ? 4u : 0u);
    sn->pad = 0;
    if (out_frn) *out_frn = frn;
    return idx;
}

static void walk_dir_rec(const WCHAR* wdir, uint64_t parent_frn, WalkBuilder* wb, int depth) {
    if (depth > 64) return;
    size_t dlen = wcslen(wdir);
    if (dlen + 4 >= 32000) return;
    WCHAR* pat = (WCHAR*)malloc((dlen + 4) * sizeof(WCHAR));
    if (!pat) return;
    memcpy(pat, wdir, dlen * sizeof(WCHAR));
    if (dlen > 0 && pat[dlen - 1] != L'\\') pat[dlen++] = L'\\';
    pat[dlen] = L'*';
    pat[dlen + 1] = L'\0';

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) { free(pat); return; }

    char utf8[768];
    do {
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
            continue;
        }
        int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        int is_reparse = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        if (depth == 0 && is_dir && (_wcsicmp(fd.cFileName, L"$RECYCLE.BIN") == 0 || _wcsicmp(fd.cFileName, L"System Volume Information") == 0)) {
            continue;
        }
        int ulen = WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, utf8, (int)sizeof(utf8) - 1, NULL, NULL);
        if (ulen <= 1) continue;
        size_t slen = (size_t)(ulen - 1);
        uint64_t fsize = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
        uint32_t mtime = filetime_to_unix32(fd.ftLastWriteTime);
        uint64_t my_frn = 0;
        walk_push(wb, parent_frn, utf8, slen, (uint8_t)is_dir, fsize, mtime, &my_frn);

        if (is_dir && !is_reparse && my_frn != 0) {
            size_t flen = wcslen(fd.cFileName);
            WCHAR* sub = (WCHAR*)malloc((dlen + flen + 1) * sizeof(WCHAR));
            if (sub) {
                memcpy(sub, pat, dlen * sizeof(WCHAR));
                memcpy(sub + dlen, fd.cFileName, (flen + 1) * sizeof(WCHAR));
                walk_dir_rec(sub, my_frn, wb, depth + 1);
                free(sub);
            }
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
    free(pat);
}

int zrqs2_build_from_dirwalk(const char* root_dir, char drive, const char* snap_path, uint64_t* out_entries) {
    zrqs2_init_tables();
    if (!root_dir || !snap_path) return 0;
    WCHAR wroot[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, root_dir, -1, wroot, 1023) <= 0) return 0;

    WalkBuilder wb;
    memset(&wb, 0, sizeof(wb));
    wb.next_syn_frn = 100ULL;
    if (!zrqs2_arena_init(&wb.arena, 1024 * 1024)) return 0;

    walk_dir_rec(wroot, 0ULL, &wb, 0);
    int ok = zrqs2_write_snapshot(snap_path, drive, ZRQS2_MODE_DIR_WALK, 0, 0, wb.nodes, wb.len, wb.arena.data, 0);
    if (out_entries) *out_entries = wb.len;
    free(wb.nodes);
    free(wb.arena.data);
    return ok;
}

// ============================================================================
// Live Delta Overlay Upsert / Delete / Rename / Compaction
// ============================================================================

static void deactivate_base_aliases(Zrqs2Volume* v, uint32_t base_idx) {
    for (size_t d = 0; d < v->delta_len; ++d) {
        if ((v->delta_nodes[d].flags & 2u) != 0 && v->delta_nodes[d].alias_base_idx == base_idx) {
            v->delta_nodes[d].flags &= ~2u;
        }
    }
}

static uint32_t push_delta_node(Zrqs2Volume* v, Zrqs2DeltaNode dn) {
    if (v->delta_len == v->delta_cap) {
        size_t nc = v->delta_cap ? v->delta_cap * 2 : 256;
        Zrqs2DeltaNode* np = (Zrqs2DeltaNode*)realloc(v->delta_nodes, nc * sizeof(Zrqs2DeltaNode));
        if (!np) return UINT32_MAX;
        v->delta_nodes = np;
        v->delta_cap = nc;
    }
    uint32_t di = (uint32_t)v->delta_len++;
    v->delta_nodes[di] = dn;
    if (v->delta_len >= 200000) v->needs_compact = 1;
    return ZRQS2_DELTA_BIT | di;
}

static uint32_t find_frn_unified(const Zrqs2Volume* v, uint64_t frn) {
    uint32_t idx = UINT32_MAX;
    if (u64map_get(&v->delta_frn_map, frn, &idx)) return idx;
    return base_frn_lookup(v, frn);
}

int zrqs2_vol_apply_delete(Zrqs2Volume* v, uint64_t frn) {
    uint32_t idx = find_frn_unified(v, frn);
    if (idx == UINT32_MAX || !node_is_alive_of(v, idx)) return 0;
    int is_dir = node_is_dir_of(v, idx);
    uint64_t old_sz = is_dir ? 0 : zrqs2_node_size(v, idx);

    if (idx & ZRQS2_DELTA_BIT) {
        uint32_t di = idx & ~ZRQS2_DELTA_BIT;
        v->delta_nodes[di].flags &= ~2u;
        if (v->delta_nodes[di].alias_base_idx != UINT32_MAX) {
            uint32_t bi = v->delta_nodes[di].alias_base_idx;
            set_base_tombstone(v, bi);
            Zrqs2BaseOverride* ov = ov_find(v, bi);
            if (ov) ov->alive = 0;
        }
    } else {
        set_base_tombstone(v, idx);
        Zrqs2BaseOverride* ov = ov_find(v, idx);
        if (ov) ov->alive = 0;
    }

    if (is_dir) { if (v->dirs_count > 0) v->dirs_count--; }
    else {
        if (v->files_count > 0) v->files_count--;
        if (v->total_bytes >= old_sz) v->total_bytes -= old_sz;
    }
    v->live_updates++;
    return 1;
}

int zrqs2_vol_apply_upsert(
    Zrqs2Volume* v,
    uint64_t frn,
    uint64_t parent_frn,
    const char* name_utf8,
    uint16_t name_len,
    uint8_t is_dir,
    uint64_t size,
    int has_size,
    uint32_t mtime,
    int has_mtime
) {
    if (!name_utf8 || name_len == 0) return 0;
    if (parent_frn == 5ULL && name_utf8[0] == '$') return 0;

    uint32_t pidx = (parent_frn == 5ULL || parent_frn == 0ULL) ? UINT32_MAX : find_frn_unified(v, parent_frn);
    if (parent_frn != 5ULL && parent_frn != 0ULL) {
        if (pidx == UINT32_MAX || !node_is_alive_of(v, pidx)) return 0;
        // If parent is a delta rename aliasing a base dir, normalize to base idx so tree links stay unified
        if (pidx & ZRQS2_DELTA_BIT) {
            uint32_t ab = v->delta_nodes[pidx & ~ZRQS2_DELTA_BIT].alias_base_idx;
            if (ab != UINT32_MAX) pidx = ab;
        }
    }

    if (!v->delta_arena.data && !zrqs2_arena_init(&v->delta_arena, 16384)) return 0;
    uint32_t idx = find_frn_unified(v, frn);

    if (idx == UINT32_MAX) {
        uint32_t noff = zrqs2_arena_push(&v->delta_arena, name_utf8, name_len);
        if (noff == UINT32_MAX) return 0;
        Zrqs2DeltaNode dn;
        memset(&dn, 0, sizeof(dn));
        dn.frn = frn;
        dn.size = is_dir ? 0 : (has_size ? size : 0);
        dn.parent_idx = pidx;
        dn.alias_base_idx = UINT32_MAX;
        dn.name_off = noff;
        dn.char_mask = zrqs2_char_mask((const uint8_t*)name_utf8, name_len);
        dn.mtime = has_mtime ? mtime : (uint32_t)now_unix_sec();
        dn.name_len = name_len;
        dn.flags = 2u | (is_dir ? 1u : 0u) | (!is_dir && s2_has_lnk_ext(name_utf8, name_len) ? 4u : 0u);
        uint32_t uid = push_delta_node(v, dn);
        if (uid == UINT32_MAX) return 0;
        u64map_put(&v->delta_frn_map, frn, uid);
        if (is_dir) v->dirs_count++;
        else { v->files_count++; v->total_bytes += dn.size; }
        v->live_updates++;
        return 1;
    }

    if (idx & ZRQS2_DELTA_BIT) {
        uint32_t di = idx & ~ZRQS2_DELTA_BIT;
        Zrqs2DeltaNode* dn = &v->delta_nodes[di];
        int was_alive = (dn->flags & 2u) != 0;
        if (!was_alive) {
            dn->flags = 2u | (is_dir ? 1u : 0u) | (!is_dir && s2_has_lnk_ext(name_utf8, name_len) ? 4u : 0u);
            if (is_dir) v->dirs_count++; else v->files_count++;
            dn->size = 0;
        }
        if (dn->name_len != name_len || memcmp(v->delta_arena.data + dn->name_off, name_utf8, name_len) != 0) {
            uint32_t noff = zrqs2_arena_push(&v->delta_arena, name_utf8, name_len);
            if (noff != UINT32_MAX) {
                dn->name_off = noff;
                dn->name_len = name_len;
                dn->char_mask = zrqs2_char_mask((const uint8_t*)name_utf8, name_len);
            }
        }
        dn->parent_idx = pidx;
        if (!is_dir && has_size) {
            if (v->total_bytes >= dn->size) v->total_bytes -= dn->size;
            dn->size = size;
            v->total_bytes += size;
        }
        if (has_mtime) dn->mtime = mtime;
        if (dn->alias_base_idx != UINT32_MAX) {
            Zrqs2BaseOverride* ov = ov_get_or_create(v, dn->alias_base_idx);
            if (ov) {
                ov->alive = 1;
                ov->new_parent_idx = pidx; ov->has_parent = 1;
                ov->new_name_off = dn->name_off; ov->new_name_len = dn->name_len; ov->has_name = 1;
                ov->new_size = dn->size; ov->new_mtime = dn->mtime; ov->has_meta = 1;
            }
        }
        v->live_updates++;
        return 1;
    }

    // Existing BASE node updated (metadata update, rename, or move!)
    uint32_t bi = idx;
    size_t old_nlen = 0;
    const char* old_nm = node_name_of(v, bi, &old_nlen);
    uint32_t old_p = node_parent_of(v, bi);
    uint64_t old_sz = is_dir ? 0 : zrqs2_node_size(v, bi);
    uint32_t old_mt = zrqs2_node_mtime(v, bi);
    int was_alive = node_is_alive_of(v, bi);
    int name_changed = (old_nlen != name_len || memcmp(old_nm, name_utf8, name_len) != 0);
    int parent_changed = (old_p != pidx);

    Zrqs2BaseOverride* ov = ov_get_or_create(v, bi);
    if (!ov) return 0;
    ov->alive = 1;
    if (!was_alive) {
        if (is_dir) v->dirs_count++; else v->files_count++;
        old_sz = 0;
    }
    if (!is_dir && has_size) {
        if (v->total_bytes >= old_sz) v->total_bytes -= old_sz;
        ov->new_size = size;
        v->total_bytes += size;
    } else {
        ov->new_size = old_sz;
    }
    ov->new_mtime = has_mtime ? mtime : old_mt;
    ov->has_meta = 1;
    if (parent_changed) {
        ov->new_parent_idx = pidx;
        ov->has_parent = 1;
    }
    if (name_changed || !was_alive) {
        uint32_t noff = zrqs2_arena_push(&v->delta_arena, name_utf8, name_len);
        if (noff == UINT32_MAX) return 0;
        ov->new_name_off = noff;
        ov->new_name_len = name_len;
        ov->has_name = 1;
        // Tombstone old base name & deactivate any prior alias so repeated renames never leave ghosts
        set_base_tombstone(v, bi);
        deactivate_base_aliases(v, bi);
        Zrqs2DeltaNode dn;
        memset(&dn, 0, sizeof(dn));
        dn.frn = frn;
        dn.size = ov->new_size;
        dn.parent_idx = parent_changed ? pidx : old_p;
        dn.alias_base_idx = bi;
        dn.name_off = noff;
        dn.char_mask = zrqs2_char_mask((const uint8_t*)name_utf8, name_len);
        dn.mtime = ov->new_mtime;
        dn.name_len = name_len;
        dn.flags = 2u | (is_dir ? 1u : 0u) | (!is_dir && s2_has_lnk_ext(name_utf8, name_len) ? 4u : 0u);
        uint32_t uid = push_delta_node(v, dn);
        if (uid != UINT32_MAX) u64map_put(&v->delta_frn_map, frn, uid);
    }
    v->live_updates++;
    return 1;
}

// Helper for path-based watchers (ReadDirectoryChangesW on ReFS V: / removable drives)
static uint32_t find_child_by_name(const Zrqs2Volume* v, uint32_t parent_idx, const char* comp, size_t clen, int require_dir) {
    uint8_t clo[256];
    if (clen == 0 || clen >= sizeof(clo)) return UINT32_MAX;
    for (size_t i = 0; i < clen; ++i) clo[i] = g_s2_lo[(uint8_t)comp[i]];

    // Check delta nodes first (newest)
    for (size_t d = 0; d < v->delta_len; ++d) {
        const Zrqs2DeltaNode* dn = &v->delta_nodes[d];
        if ((dn->flags & 2u) == 0) continue;
        if (require_dir && (dn->flags & 1u) == 0) continue;
        if (dn->parent_idx != parent_idx) continue;
        if (dn->name_len == clen && zrqs2_eq_ci((const uint8_t*)(v->delta_arena.data + dn->name_off), clen, clo, clen)) {
            return dn->alias_base_idx != UINT32_MAX ? dn->alias_base_idx : (ZRQS2_DELTA_BIT | (uint32_t)d);
        }
    }
    // Check base via unique-name char_mask + CSR postings! (O(matches) instead of O(N)!)
    if (v->base.hdr) {
        uint32_t qm = zrqs2_char_mask(clo, clen);
        uint32_t U = v->base.hdr->unique_names;
        for (uint32_t u = 0; u < U; ++u) {
            if ((v->base.char_mask[u] & qm) != qm) continue;
            uint32_t o0 = v->base.name_off[u], o1 = v->base.name_off[u + 1];
            if ((size_t)(o1 - o0) != clen) continue;
            if (!zrqs2_eq_ci((const uint8_t*)(v->base.name_bytes + o0), clen, clo, clen)) continue;
            for (uint32_t p = v->base.post_off[u]; p < v->base.post_off[u + 1]; ++p) {
                uint32_t ni = v->base.post_nodes[p];
                if (is_base_tombstoned(v, ni)) continue;
                if (require_dir && !(v->base.name_flags[ni] & ZRQS2_NF_IS_DIR)) continue;
                if (node_parent_of(v, ni) == parent_idx) return ni;
            }
        }
    }
    return UINT32_MAX;
}

static uint32_t resolve_rel_path_node(const Zrqs2Volume* v, const char* rel, uint32_t* out_parent, const char** out_base, size_t* out_blen) {
    const char* p = rel;
    while (*p == '\\' || *p == '/') p++;
    uint32_t cur = UINT32_MAX;
    while (*p) {
        const char* s = p;
        while (*p && *p != '\\' && *p != '/') p++;
        size_t clen = (size_t)(p - s);
        while (*p == '\\' || *p == '/') p++;
        if (*p == '\0') {
            if (out_parent) *out_parent = cur;
            if (out_base) *out_base = s;
            if (out_blen) *out_blen = clen;
            return find_child_by_name(v, cur, s, clen, 0);
        }
        cur = find_child_by_name(v, cur, s, clen, 1);
        if (cur == UINT32_MAX) {
            if (out_parent) *out_parent = UINT32_MAX;
            if (out_base) *out_base = s;
            if (out_blen) *out_blen = clen;
            return UINT32_MAX;
        }
    }
    return UINT32_MAX;
}

int zrqs2_vol_apply_path_upsert(Zrqs2Volume* v, const char* rel_path_utf8, uint8_t is_dir, uint64_t size, uint32_t mtime) {
    if (!rel_path_utf8 || !rel_path_utf8[0]) return 0;
    uint32_t parent_idx = UINT32_MAX;
    const char* base = NULL;
    size_t blen = 0;
    uint32_t existing = resolve_rel_path_node(v, rel_path_utf8, &parent_idx, &base, &blen);
    if (!base || blen == 0) return 0;
    if (!v->delta_arena.data && !zrqs2_arena_init(&v->delta_arena, 16384)) return 0;

    if (existing == UINT32_MAX) {
        uint32_t noff = zrqs2_arena_push(&v->delta_arena, base, blen);
        if (noff == UINT32_MAX) return 0;
        Zrqs2DeltaNode dn;
        memset(&dn, 0, sizeof(dn));
        dn.size = is_dir ? 0 : size;
        dn.parent_idx = parent_idx;
        dn.alias_base_idx = UINT32_MAX;
        dn.name_off = noff;
        dn.char_mask = zrqs2_char_mask((const uint8_t*)base, blen);
        dn.mtime = mtime ? mtime : (uint32_t)now_unix_sec();
        dn.name_len = (uint16_t)blen;
        dn.flags = 2u | (is_dir ? 1u : 0u) | (!is_dir && s2_has_lnk_ext(base, blen) ? 4u : 0u);
        if (push_delta_node(v, dn) == UINT32_MAX) return 0;
        if (is_dir) v->dirs_count++; else { v->files_count++; v->total_bytes += dn.size; }
        v->live_updates++;
        return 1;
    }
    if (existing & ZRQS2_DELTA_BIT) {
        Zrqs2DeltaNode* dn = &v->delta_nodes[existing & ~ZRQS2_DELTA_BIT];
        if (!is_dir) {
            if (v->total_bytes >= dn->size) v->total_bytes -= dn->size;
            dn->size = size;
            v->total_bytes += size;
        }
        if (mtime) dn->mtime = mtime;
        v->live_updates++;
        return 1;
    }
    Zrqs2BaseOverride* ov = ov_get_or_create(v, existing);
    if (!ov) return 0;
    uint64_t old_sz = is_dir ? 0 : zrqs2_node_size(v, existing);
    if (!is_dir) {
        if (v->total_bytes >= old_sz) v->total_bytes -= old_sz;
        ov->new_size = size;
        v->total_bytes += size;
    }
    ov->new_mtime = mtime ? mtime : zrqs2_node_mtime(v, existing);
    ov->has_meta = 1;
    ov->alive = 1;
    v->live_updates++;
    return 1;
}

int zrqs2_vol_apply_path_delete(Zrqs2Volume* v, const char* rel_path_utf8) {
    uint32_t existing = resolve_rel_path_node(v, rel_path_utf8, NULL, NULL, NULL);
    if (existing == UINT32_MAX || !node_is_alive_of(v, existing)) return 0;
    int is_dir = node_is_dir_of(v, existing);
    uint64_t old_sz = is_dir ? 0 : zrqs2_node_size(v, existing);
    if (existing & ZRQS2_DELTA_BIT) {
        v->delta_nodes[existing & ~ZRQS2_DELTA_BIT].flags &= ~2u;
    } else {
        set_base_tombstone(v, existing);
        Zrqs2BaseOverride* ov = ov_find(v, existing);
        if (ov) ov->alive = 0;
    }
    if (is_dir) { if (v->dirs_count > 0) v->dirs_count--; }
    else { if (v->files_count > 0) v->files_count--; if (v->total_bytes >= old_sz) v->total_bytes -= old_sz; }
    v->live_updates++;
    return 1;
}

int zrqs2_vol_apply_path_rename(Zrqs2Volume* v, const char* old_rel, const char* new_rel) {
    uint32_t existing = resolve_rel_path_node(v, old_rel, NULL, NULL, NULL);
    if (existing == UINT32_MAX) return 0;
    uint32_t new_parent = UINT32_MAX;
    const char* new_base = NULL;
    size_t new_blen = 0;
    resolve_rel_path_node(v, new_rel, &new_parent, &new_base, &new_blen);
    if (!new_base || new_blen == 0) return 0;
    if (!v->delta_arena.data && !zrqs2_arena_init(&v->delta_arena, 16384)) return 0;

    uint32_t noff = zrqs2_arena_push(&v->delta_arena, new_base, new_blen);
    if (noff == UINT32_MAX) return 0;

    if (existing & ZRQS2_DELTA_BIT) {
        Zrqs2DeltaNode* dn = &v->delta_nodes[existing & ~ZRQS2_DELTA_BIT];
        dn->parent_idx = new_parent;
        dn->name_off = noff;
        dn->name_len = (uint16_t)new_blen;
        dn->char_mask = zrqs2_char_mask((const uint8_t*)new_base, new_blen);
        v->live_updates++;
        return 1;
    }
    Zrqs2BaseOverride* ov = ov_get_or_create(v, existing);
    if (!ov) return 0;
    ov->alive = 1;
    ov->new_parent_idx = new_parent; ov->has_parent = 1;
    ov->new_name_off = noff; ov->new_name_len = (uint16_t)new_blen; ov->has_name = 1;
    set_base_tombstone(v, existing);
    deactivate_base_aliases(v, existing);
    Zrqs2DeltaNode dn;
    memset(&dn, 0, sizeof(dn));
    dn.size = zrqs2_node_size(v, existing);
    dn.parent_idx = new_parent;
    dn.alias_base_idx = existing;
    dn.name_off = noff;
    dn.char_mask = zrqs2_char_mask((const uint8_t*)new_base, new_blen);
    dn.mtime = zrqs2_node_mtime(v, existing);
    dn.name_len = (uint16_t)new_blen;
    int is_dir = node_is_dir_of(v, existing);
    dn.flags = 2u | (is_dir ? 1u : 0u) | (!is_dir && s2_has_lnk_ext(new_base, new_blen) ? 4u : 0u);
    push_delta_node(v, dn);
    v->live_updates++;
    return 1;
}

int zrqs2_vol_compact(Zrqs2Volume* v) {
    if (!v->loaded || !v->base.hdr || v->snapshot_path[0] == '\0') return 0;
    uint32_t base_n = v->base.hdr->node_count;
    size_t max_n = (size_t)base_n + v->delta_len;
    Zrqs2StageNode* stage = (Zrqs2StageNode*)malloc((max_n ? max_n : 1) * sizeof(Zrqs2StageNode));
    Zrqs2Arena arena = {0};
    if (!stage || !zrqs2_arena_init(&arena, v->base.hdr->name_bytes_len + v->delta_arena.len + 65536)) {
        free(stage); free(arena.data);
        return 0;
    }
    // Build unified -> synthetic FRN map so parent links preserve seamlessly across base + delta
    // Base node i uses frn = i + 100; delta node d uses frn = base_n + 100 + d (preserving real FRNs when present!)
    // Actually simpler: keep real NTFS FRN if base_frn known, else synthetic distinct 64-bit key!
    uint64_t* base_frns = (uint64_t*)calloc(base_n ? base_n : 1, sizeof(uint64_t));
    if (!base_frns) { free(stage); free(arena.data); return 0; }
    for (uint32_t i = 0; i < v->base.hdr->frn_count; ++i) {
        uint32_t ni = v->base.frn_sorted[i].node_idx;
        if (ni < base_n) base_frns[ni] = v->base.frn_sorted[i].frn_lo;
    }
    uint64_t next_syn = 0x100000000ULL;
    for (uint32_t i = 0; i < base_n; ++i) {
        if (base_frns[i] == 0) base_frns[i] = next_syn++;
    }

    size_t slen = 0;
    for (uint32_t i = 0; i < base_n; ++i) {
        if (!node_is_alive_of(v, i)) continue;
        size_t nlen = 0;
        const char* nm = node_name_of(v, i, &nlen);
        uint32_t noff = zrqs2_arena_push(&arena, nm, nlen);
        if (noff == UINT32_MAX) continue;
        uint32_t p = node_parent_of(v, i);
        uint64_t pfrn = (p == UINT32_MAX) ? 0ULL : ((p & ZRQS2_DELTA_BIT) ? v->delta_nodes[p & ~ZRQS2_DELTA_BIT].frn : base_frns[p]);
        int is_dir = node_is_dir_of(v, i);
        Zrqs2StageNode sn;
        sn.frn = base_frns[i];
        sn.parent_frn = pfrn;
        sn.size = is_dir ? 0 : zrqs2_node_size(v, i);
        sn.mtime = zrqs2_node_mtime(v, i);
        sn.name_off = noff;
        sn.name_len = (uint16_t)nlen;
        sn.flags = 2u | (is_dir ? 1u : 0u) | (!is_dir && s2_has_lnk_ext(nm, nlen) ? 4u : 0u);
        sn.pad = 0;
        stage[slen++] = sn;
    }
    for (size_t d = 0; d < v->delta_len; ++d) {
        const Zrqs2DeltaNode* dn = &v->delta_nodes[d];
        if ((dn->flags & 2u) == 0 || dn->alias_base_idx != UINT32_MAX) continue;
        uint64_t my_frn = dn->frn ? dn->frn : next_syn++;
        uint32_t noff = zrqs2_arena_push(&arena, v->delta_arena.data + dn->name_off, dn->name_len);
        if (noff == UINT32_MAX) continue;
        uint32_t p = dn->parent_idx;
        uint64_t pfrn = (p == UINT32_MAX) ? 0ULL : ((p & ZRQS2_DELTA_BIT) ? (v->delta_nodes[p & ~ZRQS2_DELTA_BIT].frn ? v->delta_nodes[p & ~ZRQS2_DELTA_BIT].frn : (0x200000000ULL + (p & ~ZRQS2_DELTA_BIT))) : base_frns[p]);
        Zrqs2StageNode sn;
        sn.frn = my_frn;
        sn.parent_frn = pfrn;
        sn.size = (dn->flags & 1u) ? 0 : dn->size;
        sn.mtime = dn->mtime;
        sn.name_off = noff;
        sn.name_len = dn->name_len;
        sn.flags = dn->flags;
        sn.pad = 0;
        stage[slen++] = sn;
    }
    free(base_frns);

    char spath[512];
    snprintf(spath, sizeof(spath), "%s", v->snapshot_path);
    uint8_t mode = v->mode;
    uint64_t jid = v->journal_id;
    int64_t usn = v->next_usn;

    // Must unmap before replacing the same snapshot file on Windows!
    unmap_base_only(&v->base);
    int ok = zrqs2_write_snapshot(spath, v->drive, mode, jid, usn, stage, slen, arena.data, 0);
    free(stage);
    free(arena.data);
    if (ok && zrqs2_map_snapshot(v, spath)) {
        v->compactions++;
        return 1;
    }
    return 0;
}

// ============================================================================
// Kernel-Enforced Caller Permission Cache + Content/Preview Reader
// ============================================================================

typedef struct {
    uint64_t key;   // ((uint64_t)vol_idx << 32) | dir_node_idx
    uint8_t  state; // 0=empty, 1=allow, 2=deny
} PermSlot;

typedef struct {
    PermSlot slots[512];
    HANDLE   caller_token;
    int      enforce;
    uint64_t denied_hits;
} PermCache;

static int perm_check_dir_path(PermCache* pc, const char* dir_path) {
    if (!pc || !pc->enforce) return 1;
    // STRICTLY FAIL-CLOSED: never open paths under service/process identity when enforce=1!
    if (!zrqs2_token_is_usable_impersonation(pc->caller_token)) return 0;


    WCHAR wpath[4096];
    if (utf8_to_wide_ext(dir_path,wpath,4096) <= 0) return 0;

    if (!ImpersonateLoggedOnUser(pc->caller_token)) {
        return 0;
    }
    HANDLE h = CreateFileW(
        wpath,
        FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS,
        NULL
    );
    RevertToSelf();
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return 1;
    }
    return 0;
}

static int perm_check_file_path(PermCache* pc, const char* file_path) {
    if (!pc || !pc->enforce) return 1;
    if (!zrqs2_token_is_usable_impersonation(pc->caller_token)) return 0;

    WCHAR wpath[4096];
    if (utf8_to_wide_ext(file_path,wpath,4096) <= 0) return 0;

    if (!ImpersonateLoggedOnUser(pc->caller_token)) return 0;
    HANDLE h = CreateFileW(
        wpath,
        FILE_READ_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );
    DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : ERROR_SUCCESS;
    if (h == INVALID_HANDLE_VALUE && err == ERROR_SHARING_VIOLATION) {
        // Locked by an active writer (e.g. registry hive / database): still enforce attribute-read ACL!
        h = CreateFileW(
            wpath,
            FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            NULL
        );
    }
    RevertToSelf();
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return 1;
    }
    return 0;
}

static int perm_check_dir_node_cached(PermCache* pc, const Zrqs2Volume* vols, int vol_idx, uint32_t dir_idx) {
    if (!pc || !pc->enforce) return 1;
    if (!zrqs2_token_is_usable_impersonation(pc->caller_token)) return 0;

    const Zrqs2Volume* v = &vols[vol_idx];
    uint64_t key = ((uint64_t)(uint32_t)vol_idx << 32) | (uint64_t)dir_idx;
    size_t slot = (size_t)(s2_hash_u64(key) & 511u);
    for (int probe = 0; probe < 16; ++probe) {
        PermSlot* ps = &pc->slots[(slot + (size_t)probe) & 511u];
        if (ps->state == 0) {
            char dir_path[4096];
            if (dir_idx == UINT32_MAX) {
                if (v->root_prefix[0]) snprintf(dir_path, sizeof(dir_path), "%s", v->root_prefix);
                else snprintf(dir_path, sizeof(dir_path), "%c:\\", v->drive);
            } else {
                if (zrqs2_build_path(v, dir_idx, dir_path, sizeof(dir_path)) == 0) return 0;
            }
            int ok = perm_check_dir_path(pc, dir_path);
            ps->key = key;
            ps->state = ok ? 1 : 2;
            return ok;
        }
        if (ps->key == key) {
            return ps->state == 1;
        }
    }
    char dir_path[4096];
    if (dir_idx == UINT32_MAX) {
        if (v->root_prefix[0]) snprintf(dir_path, sizeof(dir_path), "%s", v->root_prefix);
        else snprintf(dir_path, sizeof(dir_path), "%c:\\", v->drive);
    } else if (zrqs2_build_path(v, dir_idx, dir_path, sizeof(dir_path)) == 0) {
        return 0;
    }
    return perm_check_dir_path(pc, dir_path);
}

static int perm_check_node(PermCache* pc, const Zrqs2Volume* vols, int vol_idx, uint32_t node_idx, uint8_t is_dir) {
    if (!pc || !pc->enforce) return 1;
    if (!zrqs2_token_is_usable_impersonation(pc->caller_token)) {
        pc->denied_hits++;
        return 0;
    }
    const Zrqs2Volume* v = &vols[vol_idx];

    // Check EVERY ancestor directory from volume/watch root down to node's directory!
    // Prevents broken-inheritance child access via SeChangeNotifyPrivilege bypass traverse checking.
    uint32_t dir_chain[160];
    int dcnt = 0;
    uint32_t cur = is_dir ? node_idx : node_parent_of(v, node_idx);
    while (cur != UINT32_MAX && dcnt < 158) {
        dir_chain[dcnt++] = cur;
        uint32_t next = node_parent_of(v, cur);
        if (next == cur) break;
        cur = next;
    }
    // Always verify volume/watch root first
    if (!perm_check_dir_node_cached(pc, vols, vol_idx, UINT32_MAX)) {
        pc->denied_hits++;
        return 0;
    }
    for (int i = dcnt - 1; i >= 0; --i) {
        if (!perm_check_dir_node_cached(pc, vols, vol_idx, dir_chain[i])) {
            pc->denied_hits++;
            return 0;
        }
    }

    // For files, ALSO check file-level access so explicit file Deny ACEs & stale deleted ghosts are caught!
    if (!is_dir) {
        char fpath[4096];
        if (zrqs2_build_path(v, node_idx, fpath, sizeof(fpath)) == 0 || !perm_check_file_path(pc, fpath)) {
            pc->denied_hits++;
            return 0;
        }
    }
    return 1;
}

// Verify every ancestor directory in a raw filesystem path under caller_token (for direct preview/content calls)
static int perm_check_ancestors_raw_path(const char* full_path, HANDLE caller_token, int enforce_perms) {
    if (!enforce_perms) return 1;
    if (!zrqs2_token_is_usable_impersonation(caller_token)) return 0;
    PermCache tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.caller_token = caller_token;
    tmp.enforce = 1;

    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", full_path);
    size_t len = strlen(buf);
    if (len < 3 || buf[1] != ':') return 0;

    // Check drive root first
    char root[4] = { buf[0], ':', '\\', '\0' };
    if (!perm_check_dir_path(&tmp, root)) return 0;

    // Check every intermediate directory component before the final basename
    for (size_t i = 3; i < len; ++i) {
        if (buf[i] == '\\' || buf[i] == '/') {
            char saved = buf[i];
            buf[i] = '\0';
            int ok = perm_check_dir_path(&tmp, buf);
            buf[i] = saved;
            if (!ok) return 0;
        }
    }
    return 1;
}

static int content_match_file(
    const char* full_path,
    const uint8_t* needle_lo,
    size_t nlen,
    HANDLE caller_token,
    int enforce_perms,
    char* snippet_out,
    size_t snippet_cap,
    ULONGLONG deadline
) {
    if (snippet_out && snippet_cap > 0) snippet_out[0] = '\0';
    if (enforce_perms && !zrqs2_token_is_usable_impersonation(caller_token)) return 0;
    WCHAR wpath[4096];
    if (utf8_to_wide_ext(full_path,wpath,4096) <= 0) return 0;

    int imp = 0;
    if (enforce_perms) {
        if (!ImpersonateLoggedOnUser(caller_token)) return 0;
        imp = 1;
    }
    HANDLE hf = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (imp) RevertToSelf();
    if (hf == INVALID_HANDLE_VALUE) return 0;

    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart <= 0 || fsz.QuadPart > (8LL * 1024LL * 1024LL)) {
        CloseHandle(hf);
        return 0;
    }
    // A 127-byte UTF-8 query needs at most 254 bytes in UTF-16.
    // Re-decode the overlap so a split scalar or surrogate cannot lose a match.
    enum { CHUNK=65536, OVERLAP=512 };
    WCHAR term[128];
    int chars=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,(const char*)needle_lo,(int)nlen,term,128);
    BYTE *bytes=malloc(CHUNK+OVERLAP);
    WCHAR *wide=malloc((CHUNK+OVERLAP)*sizeof(WCHAR));
    int found=0,encoding=0;
    DWORD carry=0,left=(DWORD)fsz.QuadPart;
    unsigned line=1;
    while(chars&&bytes&&wide&&left&&GetTickCount64()<deadline) {
        DWORD got=0;
        if(!ReadFile(hf,bytes+carry,left<CHUNK?left:CHUNK,&got,NULL)||!got) break;
        left-=got;
        DWORD size=carry+got;
        if(!carry) {
            if(size>=2&&bytes[0]==255&&bytes[1]==254) encoding=1;
            else if(size>=2&&bytes[0]==254&&bytes[1]==255) encoding=2;
            else if(memchr(bytes,0,size<4096?size:4096)) break;
        }
        int n;
        if(encoding) {
            n=(int)(size/2);
            for(int j=0;j<n;j++) wide[j]=encoding==1?
                (bytes[2*j]|bytes[2*j+1]<<8):(bytes[2*j]<<8|bytes[2*j+1]);
        } else n=MultiByteToWideChar(CP_UTF8,0,(const char*)bytes,size,wide,CHUNK+OVERLAP);
        if(!n) break;
        int at=FindStringOrdinal(FIND_FROMSTART,wide,n,term,chars,TRUE);
        if(at>=0) {
            found=1;
            if(snippet_out&&snippet_cap>=180) {
                for(int j=0;j<at;j++) if(wide[j]=='\n') line++;
                int start=at>16?at-16:0,end=n<at+36?n:at+36;
                for(int j=start;j<end;j++) if(wide[j]<32) wide[j]=' ';
                int prefix=snprintf(snippet_out,snippet_cap,"L%u: ",line);
                int len=WideCharToMultiByte(CP_UTF8,0,wide+start,end-start,snippet_out+prefix,(int)snippet_cap-prefix-1,NULL,NULL);
                snippet_out[prefix+len]=0;
            }
            break;
        }
        carry=size<OVERLAP?size:OVERLAP;
        if(encoding&&((size-carry)&1)) carry++;
        for(DWORD j=0;j<size-carry;j+=encoding?2:1)
            if(encoding?wide[j/2]=='\n':bytes[j]=='\n') line++;
        memmove(bytes,bytes+size-carry,carry);
    }
    free(wide);free(bytes);CloseHandle(hf);
    return found;
}

int zrqs2_preview_file(
    const char* full_path,
    HANDLE caller_token,
    int enforce_perms,
    uint64_t* out_size,
    uint32_t* out_mtime,
    uint32_t* out_attrs,
    int* out_is_binary,
    char* snippet_buf,
    size_t snippet_cap
) {
    if (out_size) *out_size = 0;
    if (out_mtime) *out_mtime = 0;
    if (out_attrs) *out_attrs = 0;
    if (out_is_binary) *out_is_binary = 0;
    if (snippet_buf && snippet_cap > 0) snippet_buf[0] = '\0';
    if (!full_path || !full_path[0]) return 0;
    // STRICTLY FAIL-CLOSED: reject NULL/non-impersonation token and enforce all ancestor dirs!
    if (enforce_perms) {
        if (!zrqs2_token_is_usable_impersonation(caller_token)) return 0;
        if (!perm_check_ancestors_raw_path(full_path, caller_token, 1)) return 0;
    }

    WCHAR wpath[4096];
    if (utf8_to_wide_ext(full_path,wpath,4096) <= 0) return 0;

    int imp = 0;
    if (enforce_perms) {
        if (!ImpersonateLoggedOnUser(caller_token)) return 0;
        imp = 1;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad)) {
        if (imp) RevertToSelf();
        return 0;
    }
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        // Must verify directory list permission under caller token, not just attributes!
        HANDLE hd = CreateFileW(wpath, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (imp) RevertToSelf();
        if (hd == INVALID_HANDLE_VALUE) return 0;
        CloseHandle(hd);
        if (out_attrs) *out_attrs = fad.dwFileAttributes;
        if (out_size) *out_size = 0;
        if (out_mtime) *out_mtime = filetime_to_unix32(fad.ftLastWriteTime);
        return 1;
    }

    HANDLE hf = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (imp) RevertToSelf();
    if (hf == INVALID_HANDLE_VALUE) return 0;
    if (out_attrs) *out_attrs = fad.dwFileAttributes;
    if (out_size) *out_size = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    if (out_mtime) *out_mtime = filetime_to_unix32(fad.ftLastWriteTime);

    if (snippet_buf && snippet_cap > 1) {
        DWORD to_read = (DWORD)(snippet_cap - 1 > 4096 ? 4096 : snippet_cap - 1);
        uint8_t* raw = (uint8_t*)malloc(to_read + 1);
        if (raw) {
            DWORD br = 0;
            if (ReadFile(hf, raw, to_read, &br, NULL) && br > 0) {
                int bin = (memchr(raw, 0, br) != NULL);
                if (out_is_binary) *out_is_binary = bin;
                if (!bin) {
                    size_t dst = 0;
                    for (DWORD i = 0; i < br && dst + 1 < snippet_cap; ++i) {
                        uint8_t c = raw[i];
                        if (c == '\r') continue;
                        if (c == '\t') snippet_buf[dst++] = ' ';
                        else if (c == '\n' || c >= 32) snippet_buf[dst++] = (char)c;
                    }
                    snippet_buf[dst] = '\0';
                }
            }
            free(raw);
        }
    }
    CloseHandle(hf);
    return 1;
}

// ============================================================================
// High-Throughput AVX2 Char-Mask + CSR Posting Parallel Query Engine
// ============================================================================

static int ext_matches_any(const uint8_t* name, size_t nlen, const Zrqs2QuerySpec* sp) {
    if (sp->n_exts == 0) return 1;
    for (int e = 0; e < sp->n_exts; ++e) {
        size_t el = sp->ext_lens[e];
        if (nlen > el && name[nlen - el - 1] == '.' && zrqs2_eq_ci(name + nlen - el, el, (const uint8_t*)sp->exts[e], el)) {
            return 1;
        }
    }
    return 0;
}

static int resolve_scope_on_vol(const Zrqs2Volume* v, const char* path, size_t plen, uint32_t* out_node) {
    size_t pos = 0;
    if (v->root_prefix[0] != '\0') {
        size_t rlen = strlen(v->root_prefix);
        if (plen < rlen) return 0;
        for (size_t i = 0; i < rlen; ++i) {
            if (g_s2_lo[(uint8_t)path[i]] != g_s2_lo[(uint8_t)v->root_prefix[i]]) return 0;
        }
        pos = rlen;
    } else {
        if (plen < 2 || path[1] != ':' || g_s2_lo[(uint8_t)path[0]] != g_s2_lo[(uint8_t)v->drive]) return 0;
        pos = 2;
    }
    while (pos < plen && (path[pos] == '\\' || path[pos] == '/')) pos++;
    if (pos >= plen) { *out_node = UINT32_MAX; return 1; }

    uint32_t cur = UINT32_MAX;
    while (pos < plen) {
        size_t s = pos;
        while (pos < plen && path[pos] != '\\' && path[pos] != '/') pos++;
        size_t clen = pos - s;
        while (pos < plen && (path[pos] == '\\' || path[pos] == '/')) pos++;
        if (clen == 0) continue;
        cur = find_child_by_name(v, cur, path + s, clen, 1);
        if (cur == UINT32_MAX) return 0;
    }
    *out_node = cur;
    return 1;
}

static int node_is_under_s2(const Zrqs2Volume* v, uint32_t idx, uint32_t anc) {
    if (anc == UINT32_MAX) return 1;
    uint32_t cur = node_parent_of(v, idx);
    int hops = 0;
    while (cur != UINT32_MAX && hops++ < 160) {
        if (cur == anc) return 1;
        cur = node_parent_of(v, cur);
    }
    return 0;
}

typedef struct {
    uint64_t sort_key;
    uint64_t score;
    uint64_t size;
    uint32_t mtime;
    int      vol_idx;
    uint32_t node_idx;
    uint8_t  is_dir;
    const Zrqs2Volume *volume;
} CandHit;

static inline int cand_better(const CandHit* a, const CandHit* b, uint8_t sort_mode) {
    if(sort_mode==ZRQ_SORT_NAME_ASC || sort_mode==ZRQ_SORT_PATH_ASC) {
        if(sort_mode==ZRQ_SORT_NAME_ASC) {
            size_t na=0,nb=0;
            const char *pa=node_name_of(a->volume,a->node_idx,&na);
            const char *pb=node_name_of(b->volume,b->node_idx,&nb);
            int c=_strnicmp(pa,pb,na<nb?na:nb);
            if(c) return c<0;
            if(na!=nb) return na<nb;
        }
        char pa[4096]={0},pb[4096]={0};
        size_t na=zrqs2_build_path(a->volume,a->node_idx,pa,sizeof(pa));
        size_t nb=zrqs2_build_path(b->volume,b->node_idx,pb,sizeof(pb));
        if(!na||!nb) return na>nb;
        return _stricmp(pa,pb)<0;
    }
    if (sort_mode == ZRQ_SORT_SIZE_DESC) {
        if (a->size != b->size) return a->size > b->size;
        return a->score > b->score;
    }
    if (sort_mode == ZRQ_SORT_DATE_DESC) {
        if (a->mtime != b->mtime) return a->mtime > b->mtime;
        return a->score > b->score;
    }
    return a->score > b->score;
}

typedef struct {
    uint32_t dir_idx;
    uint8_t  matched_mask; // bitmask of tokens found in this dir or its ancestors
    uint8_t  valid;
} AncCacheSlot;

typedef struct {
    const Zrqs2Volume* vol;
    int vol_idx;
    const Zrqs2QuerySpec* spec;
    uint32_t start_idx;
    uint32_t end_idx;
    uint32_t scope_node;
    int has_scope_node;
    int scan_mode; // 0 = unique_names AVX2+CSR, 1 = linear base nodes, 2 = delta overlay
    size_t cap_hits;
    CandHit hits[512];
    size_t hit_count;
    uint64_t matched;
    AncCacheSlot anc_cache[512];
} S2WorkerTask;

// Fast ancestor token match using base char_mask + per-worker 512-slot directory cache (zero path copies!)
static uint8_t ancestor_tok_mask(S2WorkerTask* t, uint32_t dir_idx) {
    if (dir_idx == UINT32_MAX) return 0;
    size_t slot = (size_t)(s2_hash_u64(dir_idx) & 511u);
    if (t->anc_cache[slot].valid && t->anc_cache[slot].dir_idx == dir_idx) {
        return t->anc_cache[slot].matched_mask;
    }
    const Zrqs2Volume* v = t->vol;
    const Zrqs2QuerySpec* sp = t->spec;
    const Zrqs2Mapped* m = &v->base;
    uint8_t mask = 0;
    uint8_t full = (uint8_t)((1 << sp->n_toks) - 1);
    uint32_t cur = dir_idx;
    int hops = 0;
    while (cur != UINT32_MAX && mask != full && hops++ < 64) {
        size_t cs = (size_t)(s2_hash_u64(cur) & 511u);
        if (t->anc_cache[cs].valid && t->anc_cache[cs].dir_idx == cur) {
            mask |= t->anc_cache[cs].matched_mask;
            break;
        }
        if ((cur & ZRQS2_DELTA_BIT) == 0 && m->hdr && cur < m->hdr->node_count && !ov_find(v, cur)) {
            uint32_t nid = m->name_flags[cur] & ZRQS2_NF_NAME_MASK;
            uint32_t cm = m->char_mask[nid];
            for (int k = 0; k < sp->n_toks; ++k) {
                if ((mask & (1u << k)) != 0) continue;
                if ((cm & sp->tok_masks[k]) == sp->tok_masks[k]) {
                    uint32_t o0 = m->name_off[nid], o1 = m->name_off[nid + 1];
                    if (zrqs2_contains_ci((const uint8_t*)(m->name_bytes + o0), (size_t)(o1 - o0), sp->toks[k], sp->tok_lens[k])) {
                        mask |= (uint8_t)(1u << k);
                    }
                }
            }
            cur = m->parent_idx[cur];
        } else {
            size_t nlen = 0;
            const char* nm = node_name_of(v, cur, &nlen);
            for (int k = 0; k < sp->n_toks; ++k) {
                if ((mask & (1u << k)) != 0) continue;
                if (zrqs2_contains_ci((const uint8_t*)nm, nlen, sp->toks[k], sp->tok_lens[k])) {
                    mask |= (uint8_t)(1u << k);
                }
            }
            cur = node_parent_of(v, cur);
        }
    }
    t->anc_cache[slot].dir_idx = dir_idx;
    t->anc_cache[slot].matched_mask = mask;
    t->anc_cache[slot].valid = 1;
    return mask;
}

static void task_consider_node(
    S2WorkerTask* t,
    uint32_t node_idx,
    const uint8_t* name,
    size_t nlen,
    uint8_t is_dir,
    uint8_t is_lnk,
    int base_mask,
    char* path_buf,
    size_t path_cap
) {
    const Zrqs2Volume* v = t->vol;
    const Zrqs2QuerySpec* sp = t->spec;

    if (sp->files_only && is_dir) return;
    if (sp->dirs_only && !is_dir) return;

    // Fast ancestor token verification via cached char_mask (avoids touching size/mtime or full path!)
    int full_mask = (1 << sp->n_toks) - 1;
    if (sp->n_toks > 0 && base_mask != full_mask) {
        uint32_t p = node_parent_of(v, node_idx);
        uint8_t am = ancestor_tok_mask(t, p);
        if ((base_mask | (int)am) != full_mask) {
            // Rare fallback if a token contains '\' spanning path separators
            int has_sep = 0;
            for (int k = 0; k < sp->n_toks; ++k) {
                if (((base_mask | (int)am) & (1 << k)) == 0 && memchr(sp->toks[k], '\\', sp->tok_lens[k]) != NULL) {
                    has_sep = 1; break;
                }
            }
            if (!has_sep) return;
            size_t flen = zrqs2_build_path(v, node_idx, path_buf, path_cap);
            if (flen == 0) return;
            for (int k = 0; k < sp->n_toks; ++k) {
                if (((base_mask | (int)am) & (1 << k)) != 0) continue;
                if (!zrqs2_contains_ci((const uint8_t*)path_buf, flen, sp->toks[k], sp->tok_lens[k])) return;
            }
        }
    }

    int need_size = (sp->min_size > 0 || sp->max_size > 0 || sp->sort_mode == ZRQ_SORT_SIZE_DESC);
    uint64_t sz = 0;
    if (need_size) {
        sz = is_dir ? 0 : zrqs2_node_size(v, node_idx);
        if (sp->min_size > 0 && (is_dir || sz < sp->min_size)) return;
        if (sp->max_size > 0 && (is_dir || sz > sp->max_size)) return;
    }

    int need_mtime = (sp->min_mtime > 0 || sp->max_mtime > 0 || sp->sort_mode == ZRQ_SORT_DATE_DESC);
    uint32_t mt = 0;
    if (need_mtime) {
        mt = zrqs2_node_mtime(v, node_idx);
        if (sp->min_mtime > 0 && mt < sp->min_mtime) return;
        if (sp->max_mtime > 0 && mt > sp->max_mtime) return;
    }

    if (t->has_scope_node && !node_is_under_s2(v, node_idx, t->scope_node)) return;

    t->matched++;

    // Upper-bound score check BEFORE walking parent hops or faulting cold size/mtime pages!
    uint64_t base_score = 100;
    if (sp->n_toks == 0) {
        base_score = (sp->min_size > 0) ? (1000000ULL + (sz >> 10)) : (is_dir ? 200 : 150);
    } else {
        for (int k = 0; k < sp->n_toks; ++k) {
            if (base_mask & (1 << k)) {
                if (zrqs2_eq_ci(name, nlen, sp->toks[k], sp->tok_lens[k])) base_score += 1000;
                else if (zrqs2_starts_ci(name, nlen, sp->toks[k], sp->tok_lens[k])) base_score += 450;
                else base_score += 220;
            } else {
                base_score += 60;
            }
        }
        if (sp->boost_apps && is_lnk) base_score += 180;
    }
    size_t cap = t->cap_hits;
    if (sp->sort_mode == ZRQ_SORT_RELEVANCE && t->hit_count >= cap && base_score <= t->hits[t->hit_count - 1].score) {
        return; // Cannot beat current top-K even with 0 depth penalty — skip parent walk & cold columns!
    }

    uint64_t score = base_score;
    if (sp->n_toks > 0) {
        uint32_t hops = 0, cur = node_parent_of(v, node_idx);
        while (cur != UINT32_MAX && hops < 24) { cur = node_parent_of(v, cur); hops++; }
        uint64_t pen = (uint64_t)hops * 4 + (nlen > 40 ? 40 : nlen) / 2;
        score = score > pen ? (score - pen) : 1;
    }

    // Only fault size/mtime pages for the tiny handful of nodes actually entering top-K!
    if (sp->sort_mode == ZRQ_SORT_RELEVANCE && t->hit_count >= cap && score <= t->hits[t->hit_count - 1].score) {
        return;
    }
    if (!need_size && !is_dir) sz = zrqs2_node_size(v, node_idx);
    if (!need_mtime) mt = zrqs2_node_mtime(v, node_idx);

    CandHit cand = { score, score, sz, mt, t->vol_idx, node_idx, is_dir, v };
    if (t->hit_count < cap || cand_better(&cand, &t->hits[t->hit_count - 1], sp->sort_mode)) {
        // Only materialize paths for prospective winners. Apply display rules
        // before admission so excluded hits can never displace visible ones.
        if(sp->exclusions&&(!zrqs2_build_path(v,node_idx,path_buf,path_cap)||excluded_path(sp->exclusions,path_buf))) return;
        size_t k = t->hit_count < cap ? t->hit_count++ : cap - 1;
        t->hits[k] = cand;
        while (k > 0 && cand_better(&t->hits[k], &t->hits[k - 1], sp->sort_mode)) {
            CandHit tmp = t->hits[k - 1];
            t->hits[k - 1] = t->hits[k];
            t->hits[k] = tmp;
            k--;
        }
    }
}

static void eval_unique_name(S2WorkerTask* t, uint32_t u, char* path_buf, size_t path_cap) {
    const Zrqs2Volume* v = t->vol;
    const Zrqs2Mapped* m = &v->base;
    const Zrqs2QuerySpec* sp = t->spec;

    uint32_t o0 = m->name_off[u], o1 = m->name_off[u + 1];
    const uint8_t* nm = (const uint8_t*)(m->name_bytes + o0);
    size_t nlen = (size_t)(o1 - o0);

    if (sp->n_exts > 0 && !ext_matches_any(nm, nlen, sp)) return;

    int base_mask = 0;
    if (sp->n_toks > 0) {
        if (sp->n_toks == 1) {
            if (!zrqs2_contains_ci(nm, nlen, sp->toks[0], sp->tok_lens[0])) return;
            base_mask = 1;
        } else {
            for (int k = 0; k < sp->n_toks; ++k) {
                if ((m->char_mask[u] & sp->tok_masks[k]) == sp->tok_masks[k]
                    && zrqs2_contains_ci(nm, nlen, sp->toks[k], sp->tok_lens[k])) {
                    base_mask |= (1 << k);
                }
            }
            if (base_mask == 0) return;
        }
    }

    uint32_t p0 = m->post_off[u], p1 = m->post_off[u + 1];
    for (uint32_t p = p0; p < p1; ++p) {
        uint32_t ni = m->post_nodes[p];
        if (is_base_tombstoned(v, ni)) continue;
        uint32_t nf = m->name_flags[ni];
        uint8_t is_dir = (nf & ZRQS2_NF_IS_DIR) ? 1 : 0;
        uint8_t is_lnk = (nf & ZRQS2_NF_IS_LNK) ? 1 : 0;
        if (sp->n_exts > 0 && is_dir) continue;
        task_consider_node(t, ni, nm, nlen, is_dir, is_lnk, base_mask, path_buf, path_cap);
    }
}

#if defined(__clang__) || defined(__GNUC__)
#define ZRQ_AVX2_FN __attribute__((target("avx2")))
#else
#define ZRQ_AVX2_FN
#endif

static ZRQ_AVX2_FN void scan_mask_1tok_avx2(S2WorkerTask* t, const uint32_t* cm, uint32_t u, uint32_t end, uint32_t qm, char* path_buf, size_t path_cap) {
    __m256i vq = _mm256_set1_epi32((int)qm);
    for (; u + 8 <= end; u += 8) {
        __m256i vm = _mm256_loadu_si256((const __m256i*)(cm + u));
        __m256i hit = _mm256_cmpeq_epi32(_mm256_and_si256(vm, vq), vq);
        int bits = _mm256_movemask_ps(_mm256_castsi256_ps(hit));
        while (bits) {
            unsigned long b = 0;
            _BitScanForward(&b, (unsigned long)bits);
            eval_unique_name(t, u + (uint32_t)b, path_buf, path_cap);
            bits &= bits - 1;
        }
    }
    for (; u < end; ++u) {
        if ((cm[u] & qm) == qm) eval_unique_name(t, u, path_buf, path_cap);
    }
}

static ZRQ_AVX2_FN void scan_mask_2tok_avx2(S2WorkerTask* t, const uint32_t* cm, uint32_t u, uint32_t end, uint32_t q0, uint32_t q1, char* path_buf, size_t path_cap) {
    __m256i v0 = _mm256_set1_epi32((int)q0);
    __m256i v1 = _mm256_set1_epi32((int)q1);
    for (; u + 8 <= end; u += 8) {
        __m256i vm = _mm256_loadu_si256((const __m256i*)(cm + u));
        __m256i h0 = _mm256_cmpeq_epi32(_mm256_and_si256(vm, v0), v0);
        __m256i h1 = _mm256_cmpeq_epi32(_mm256_and_si256(vm, v1), v1);
        int bits = _mm256_movemask_ps(_mm256_castsi256_ps(_mm256_or_si256(h0, h1)));
        while (bits) {
            unsigned long b = 0;
            _BitScanForward(&b, (unsigned long)bits);
            eval_unique_name(t, u + (uint32_t)b, path_buf, path_cap);
            bits &= bits - 1;
        }
    }
    for (; u < end; ++u) {
        uint32_t m = cm[u];
        if ((m & q0) == q0 || (m & q1) == q1) eval_unique_name(t, u, path_buf, path_cap);
    }
}

static DWORD WINAPI s2_query_worker(LPVOID arg) {
    S2WorkerTask* t = (S2WorkerTask*)arg;
    const Zrqs2Volume* v = t->vol;
    const Zrqs2QuerySpec* sp = t->spec;
    char path_buf[4096];

    if (t->scan_mode == 0 && v->base.hdr) {
        const uint32_t* cm = v->base.char_mask;
        uint32_t u = t->start_idx;
        uint32_t end = t->end_idx;

        if (sp->n_toks == 1) {
            scan_mask_1tok_avx2(t, cm, u, end, sp->tok_masks[0], path_buf, sizeof(path_buf));
        } else if (sp->n_toks == 2) {
            scan_mask_2tok_avx2(t, cm, u, end, sp->tok_masks[0], sp->tok_masks[1], path_buf, sizeof(path_buf));
        } else if (sp->n_toks > 2) {
            for (; u < end; ++u) {
                uint32_t m = cm[u];
                int any = 0;
                for (int k = 0; k < sp->n_toks; ++k) {
                    if ((m & sp->tok_masks[k]) == sp->tok_masks[k]) { any = 1; break; }
                }
                if (any) eval_unique_name(t, u, path_buf, sizeof(path_buf));
            }
        } else {
            // Extension-only scan over unique names (e.g. ext:blood) -> fast bit 29 ('.') filter first!
            uint32_t dot_bit = (1u << 29);
            for (; u < end; ++u) {
                if ((cm[u] & dot_bit) == dot_bit) eval_unique_name(t, u, path_buf, sizeof(path_buf));
            }
        }
    } else if (t->scan_mode == 1 && v->base.hdr) {
        // Linear base scan (min_size / min_mtime / scope-only queries with no tokens & no ext)
        const Zrqs2Mapped* m = &v->base;
        for (uint32_t ni = t->start_idx; ni < t->end_idx; ++ni) {
            if (is_base_tombstoned(v, ni)) continue;
            uint32_t nf = m->name_flags[ni];
            uint8_t is_dir = (nf & ZRQS2_NF_IS_DIR) ? 1 : 0;
            if (sp->files_only && is_dir) continue;
            if (sp->dirs_only && !is_dir) continue;
            if (sp->min_size > 0 && (is_dir || (m->size_u32[ni] < sp->min_size && m->size_u32[ni] != 0xFFFFFFFFu))) continue;
            if (sp->min_mtime > 0 && m->mtime_u32[ni] < sp->min_mtime) continue;
            uint32_t nid = nf & ZRQS2_NF_NAME_MASK;
            uint32_t o0 = m->name_off[nid], o1 = m->name_off[nid + 1];
            task_consider_node(t, ni, (const uint8_t*)(m->name_bytes + o0), (size_t)(o1 - o0), is_dir, (nf & ZRQS2_NF_IS_LNK) ? 1 : 0, 0, path_buf, sizeof(path_buf));
        }
    } else if (t->scan_mode == 2) {
        // Delta overlay scan (live creates & renames)
        for (uint32_t d = t->start_idx; d < t->end_idx; ++d) {
            const Zrqs2DeltaNode* dn = &v->delta_nodes[d];
            if ((dn->flags & 2u) == 0) continue;
            uint8_t is_dir = (dn->flags & 1u) ? 1 : 0;
            const uint8_t* nm = (const uint8_t*)(v->delta_arena.data + dn->name_off);
            size_t nlen = dn->name_len;
            if (sp->n_exts > 0 && (is_dir || !ext_matches_any(nm, nlen, sp))) continue;
            int base_mask = 0;
            if (sp->n_toks > 0) {
                for (int k = 0; k < sp->n_toks; ++k) {
                    if ((dn->char_mask & sp->tok_masks[k]) == sp->tok_masks[k]
                        && zrqs2_contains_ci(nm, nlen, sp->toks[k], sp->tok_lens[k])) {
                        base_mask |= (1 << k);
                    }
                }
                if (base_mask == 0) continue;
            }
            uint32_t uid = (dn->alias_base_idx != UINT32_MAX) ? dn->alias_base_idx : (ZRQS2_DELTA_BIT | d);
            task_consider_node(t, uid, nm, nlen, is_dir, (dn->flags & 4u) ? 1 : 0, base_mask, path_buf, sizeof(path_buf));
        }
    }
    return 0;
}

void zrqs2_query_volumes(
    Zrqs2Volume* vols,
    int vol_count,
    const Zrqs2QuerySpec* spec,
    Zrqs2Hit* out_hits,
    uint32_t max_out,
    Zrqs2QueryStats* stats_out
) {
    zrqs2_init_tables();
    memset(stats_out, 0, sizeof(*stats_out));
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    // STRICTLY FAIL-CLOSED: reject any permission-enforced query without a usable caller impersonation token!
    if (spec->enforce_perms && !zrqs2_token_is_usable_impersonation(spec->caller_token)) {
        stats_out->auth_denied = 1;
        return;
    }

    uint32_t want_limit = spec->limit == 0 ? 25 : spec->limit;
    if (want_limit > 128) want_limit = 128;
    if (want_limit > max_out) want_limit = max_out;
    uint32_t safe_offset = spec->offset > 1000 ? 1000 : spec->offset;
    // Oversample candidate pool when permission filtering, content search, or name/path sort is active
    size_t cand_cap = want_limit + safe_offset;
    if (spec->content_len > 0) cand_cap = 256;
    else if (spec->enforce_perms || spec->sort_mode >= ZRQ_SORT_NAME_ASC) cand_cap = cand_cap * 3 + 32;
    if (cand_cap > 512) cand_cap = 512;

    PermCache pcache;
    memset(&pcache, 0, sizeof(pcache));
    pcache.caller_token = spec->caller_token;
    pcache.enforce = spec->enforce_perms;

    int locked[ZRQS2_MAX_VOLUMES] = {0};
    for (int vi = 0; vi < vol_count && vi < ZRQS2_MAX_VOLUMES; ++vi) {
        if (!vols[vi].loaded) continue;
        if (spec->drive_lo != 0 && g_s2_lo[(uint8_t)vols[vi].drive] != spec->drive_lo) continue;
        AcquireSRWLockShared(&vols[vi].rwlock);
        locked[vi] = 1;
    }

    int scope_vol = -1;
    uint32_t scope_node = UINT32_MAX;
    size_t slen = strlen(spec->scope);
    if (slen > 0) {
        for (int vi = 0; vi < vol_count && vi < ZRQS2_MAX_VOLUMES; ++vi) {
            if (!locked[vi]) continue;
            if (resolve_scope_on_vol(&vols[vi], spec->scope, slen, &scope_node)) {
                scope_vol = vi;
                break;
            }
        }
        if (scope_vol < 0) {
            for (int vi = 0; vi < vol_count && vi < ZRQS2_MAX_VOLUMES; ++vi) if (locked[vi]) ReleaseSRWLockShared(&vols[vi].rwlock);
            return;
        }
        // Fail-closed scope permission check BEFORE scanning!
        if (spec->enforce_perms) {
            int scope_ok = (scope_node == UINT32_MAX)
                ? perm_check_dir_node_cached(&pcache, vols, scope_vol, UINT32_MAX)
                : perm_check_node(&pcache, vols, scope_vol, scope_node, 1);
            if (!scope_ok) {
                for (int vi = 0; vi < vol_count && vi < ZRQS2_MAX_VOLUMES; ++vi) if (locked[vi]) ReleaseSRWLockShared(&vols[vi].rwlock);
                QueryPerformanceCounter(&t1);
                stats_out->elapsed_us = (uint64_t)(((t1.QuadPart - t0.QuadPart) * 1000000LL) / freq.QuadPart);
                return;
            }
        }
    }

    int use_unique_scan = (spec->n_toks > 0 || spec->n_exts > 0);
    S2WorkerTask tasks[16];
    HANDLE threads[16];
    int n_tasks = 0;

    // Schedule base scan tasks across up to 8 threads proportional to volume work
    int vol_splits[ZRQS2_MAX_VOLUMES] = {0};
    int assigned = 0;
    uint64_t total_work = 0;
    for (int vi = 0; vi < vol_count && vi < ZRQS2_MAX_VOLUMES; ++vi) {
        if (!locked[vi]) continue;
        if (scope_vol >= 0 && vi != scope_vol) continue;
        stats_out->total_entries += vols[vi].files_count + vols[vi].dirs_count;
        uint32_t w = vols[vi].base.hdr ? (use_unique_scan ? vols[vi].base.hdr->unique_names : vols[vi].base.hdr->node_count) : 0;
        if (w > 0) {
            vol_splits[vi] = 1;
            assigned++;
            total_work += w;
        }
    }
    while (assigned < 8 && total_work > 0) {
        int best_vi = -1;
        double best_per = 0.0;
        for (int vi = 0; vi < vol_count && vi < ZRQS2_MAX_VOLUMES; ++vi) {
            if (vol_splits[vi] <= 0) continue;
            uint32_t w = use_unique_scan ? vols[vi].base.hdr->unique_names : vols[vi].base.hdr->node_count;
            if (w < 32768) continue;
            double per = (double)w / (double)vol_splits[vi];
            if (per > best_per) { best_per = per; best_vi = vi; }
        }
        if (best_vi < 0) break;
        vol_splits[best_vi]++;
        assigned++;
    }

    for (int vi = 0; vi < vol_count && vi < ZRQS2_MAX_VOLUMES && n_tasks < 12; ++vi) {
        if (vol_splits[vi] <= 0) continue;
        uint32_t w = use_unique_scan ? vols[vi].base.hdr->unique_names : vols[vi].base.hdr->node_count;
        int splits = vol_splits[vi];
        for (int k = 0; k < splits && n_tasks < 12; ++k) {
            S2WorkerTask* tk = &tasks[n_tasks++];
            memset(tk, 0, sizeof(*tk));
            tk->vol = &vols[vi];
            tk->vol_idx = vi;
            tk->spec = spec;
            tk->start_idx = (uint32_t)(((uint64_t)w * (uint64_t)k) / (uint64_t)splits);
            tk->end_idx = (uint32_t)(((uint64_t)w * (uint64_t)(k + 1)) / (uint64_t)splits);
            tk->scope_node = (scope_vol == vi) ? scope_node : UINT32_MAX;
            tk->has_scope_node = (scope_vol == vi && scope_node != UINT32_MAX);
            tk->scan_mode = use_unique_scan ? 0 : 1;
            tk->cap_hits = cand_cap;
        }
        // Always include delta overlay task if non-empty
        if (vols[vi].delta_len > 0 && n_tasks < 16) {
            S2WorkerTask* tk = &tasks[n_tasks++];
            memset(tk, 0, sizeof(*tk));
            tk->vol = &vols[vi];
            tk->vol_idx = vi;
            tk->spec = spec;
            tk->start_idx = 0;
            tk->end_idx = (uint32_t)vols[vi].delta_len;
            tk->scope_node = (scope_vol == vi) ? scope_node : UINT32_MAX;
            tk->has_scope_node = (scope_vol == vi && scope_node != UINT32_MAX);
            tk->scan_mode = 2;
            tk->cap_hits = cand_cap;
        }
    }

    // Process-wide bounded parallel scan admission (max 8 helper threads total across all clients!)
    HANDLE scan_sem = get_scan_sem();
    int spawned = 0;
    for (int i = 0; i < n_tasks - 1; ++i) {
        if (scan_sem && WaitForSingleObject(scan_sem, 0) == WAIT_OBJECT_0) {
            threads[spawned] = CreateThread(NULL, 0, s2_query_worker, &tasks[i], 0, NULL);
            if (threads[spawned]) {
                spawned++;
            } else {
                ReleaseSemaphore(scan_sem, 1, NULL);
                s2_query_worker(&tasks[i]);
            }
        } else {
            s2_query_worker(&tasks[i]);
        }
    }
    if (n_tasks > 0) s2_query_worker(&tasks[n_tasks - 1]);
    if (spawned > 0) {
        WaitForMultipleObjects((DWORD)spawned, threads, TRUE, INFINITE);
        for (int i = 0; i < spawned; ++i) CloseHandle(threads[i]);
        if (scan_sem) ReleaseSemaphore(scan_sem, spawned, NULL);
    }

    // Merge candidate top-K across tasks
    CandHit merged[512];
    size_t merged_cnt = 0;
    uint64_t matched_total = 0;
    for (int i = 0; i < n_tasks; ++i) {
        matched_total += tasks[i].matched;
        for (size_t j = 0; j < tasks[i].hit_count; ++j) {
            CandHit h = tasks[i].hits[j];
            if (merged_cnt < cand_cap || cand_better(&h, &merged[merged_cnt - 1], spec->sort_mode)) {
                size_t k = merged_cnt < cand_cap ? merged_cnt++ : cand_cap - 1;
                merged[k] = h;
                while (k > 0 && cand_better(&merged[k], &merged[k - 1], spec->sort_mode)) {
                    CandHit tmp = merged[k - 1];
                    merged[k - 1] = merged[k];
                    merged[k] = tmp;
                    k--;
                }
            }
        }
    }

    uint8_t content_lo[128];
    for (size_t i = 0; i < spec->content_len && i < sizeof(content_lo); ++i) {
        content_lo[i] = g_s2_lo[(uint8_t)spec->content_needle[i]];
    }

    uint32_t skipped = 0;
    uint32_t out_n = 0;
    uint64_t content_hits = 0;
    uint64_t authorized_seen = 0;
    uint64_t content_deadline_ms = (spec->content_len > 0) ? (GetTickCount64() + 2500ULL) : 0;
    // Inspect candidates through kernel NTFS ACL checks + bounded content search (no existence oracle!)
    for (size_t i = 0; i < merged_cnt; ++i) {
        if (out_n >= want_limit && (!spec->enforce_perms || matched_total > merged_cnt)) break;
        const CandHit* c = &merged[i];
        if (!perm_check_node(&pcache, vols, c->vol_idx, c->node_idx, c->is_dir)) continue;

        char pbuf[4096];
        size_t plen = zrqs2_build_path(&vols[c->vol_idx], c->node_idx, pbuf, sizeof(pbuf));
        if (plen == 0) continue;

        char snip[192] = "";
        if (spec->content_len > 0) {
            if (c->is_dir) continue;
            if (stats_out->content_scanned >= 256 || GetTickCount64() >= content_deadline_ms) break;
            stats_out->content_scanned++;
            if (!content_match_file(pbuf, content_lo, spec->content_len, spec->caller_token, spec->enforce_perms, snip, sizeof(snip),content_deadline_ms)) {
                continue;
            }
            content_hits++;
        }

        authorized_seen++;
        if (skipped < safe_offset) { skipped++; continue; }
        if (out_n >= want_limit) continue;

        Zrqs2Hit* dst = &out_hits[out_n++];
        dst->score = c->score;
        dst->size = c->size;
        dst->mtime = c->mtime;
        dst->vol_idx = c->vol_idx;
        dst->node_idx = c->node_idx;
        dst->is_dir = c->is_dir;
        snprintf(dst->path, sizeof(dst->path), "%s", pbuf);
        snprintf(dst->snippet, sizeof(dst->snippet), "%s", snip);
    }

    for (int vi = 0; vi < vol_count && vi < ZRQS2_MAX_VOLUMES; ++vi) {
        if (locked[vi]) ReleaseSRWLockShared(&vols[vi].rwlock);
    }


    QueryPerformanceCounter(&t1);
    if (spec->content_len > 0) {
        stats_out->matched_total = content_hits;
    } else if (spec->enforce_perms) {
        // Prevent existence oracle: never expose raw unauthorized match counts or denied_count to callers!
        if (matched_total <= merged_cnt) {
            stats_out->matched_total = authorized_seen;
        } else {
            uint64_t adj = (matched_total > pcache.denied_hits) ? (matched_total - pcache.denied_hits) : 0;
            stats_out->matched_total = (adj < authorized_seen) ? authorized_seen : adj;
        }
    } else {
        stats_out->matched_total = matched_total;
    }
    stats_out->denied_count = 0; // Never expose denied count as an existence oracle!
    stats_out->elapsed_us = (uint64_t)(((t1.QuadPart - t0.QuadPart) * 1000000LL) / freq.QuadPart);
    stats_out->hit_count = out_n;
}

// ============================================================================
// O(N) Memoized Permission-Aware Disk Usage (`du:`) over Base + Delta
// ============================================================================

typedef struct {
    uint32_t node_idx;
    uint64_t bytes;
    uint64_t files;
    uint64_t dirs;
    uint8_t  is_dir;
} S2DuItem;

static int cmp_s2_du_desc(const void* a, const void* b) {
    uint64_t ba = ((const S2DuItem*)a)->bytes;
    uint64_t bb = ((const S2DuItem*)b)->bytes;
    return (bb > ba) - (bb < ba);
}

int zrqs2_du_volumes(
    Zrqs2Volume* vols,
    int vol_count,
    const char* target_path,
    size_t target_len,
    uint32_t limit,
    HANDLE caller_token,
    int enforce_perms,
    Zrqs2DuEntry* out_items,
    uint32_t max_out,
    Zrqs2DuStats* stats_out
) {
    zrqs2_init_tables();
    memset(stats_out, 0, sizeof(*stats_out));
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    // STRICTLY FAIL-CLOSED: reject any permission-enforced DU without a usable caller impersonation token!
    if (enforce_perms && !zrqs2_token_is_usable_impersonation(caller_token)) {
        return -1;
    }

    if (limit == 0 || limit > max_out) limit = max_out;
    if (limit > 128) limit = 128;

    if (target_len == 0) {
        uint32_t n = 0;
        for (int vi = 0; vi < vol_count && vi < ZRQS2_MAX_VOLUMES && n < limit; ++vi) {
            if (!vols[vi].loaded) continue;
            char vroot[512];
            if (vols[vi].root_prefix[0]) snprintf(vroot, sizeof(vroot), "%s", vols[vi].root_prefix);
            else snprintf(vroot, sizeof(vroot), "%c:\\", vols[vi].drive);

            if (enforce_perms) {
                // Compute exact fail-closed permission-filtered volume aggregate (never raw privileged totals!)
                Zrqs2DuEntry dummy[1];
                Zrqs2DuStats vst;
                int rc = zrqs2_du_volumes(&vols[vi], 1, vroot, strlen(vroot), 1, caller_token, 1, dummy, 1, &vst);
                if (rc <= 0) continue;
                stats_out->total_bytes += vst.total_bytes;
                stats_out->total_files += vst.total_files;
                stats_out->total_dirs += vst.total_dirs;
                out_items[n].bytes = vst.total_bytes;
                out_items[n].files = vst.total_files;
                out_items[n].dirs = vst.total_dirs;
                out_items[n].is_dir = 1;
                snprintf(out_items[n].path, sizeof(out_items[n].path), "%s", vroot);
                n++;
            } else {
                AcquireSRWLockShared(&vols[vi].rwlock);
                uint64_t vb = vols[vi].total_bytes, vf = vols[vi].files_count, vd = vols[vi].dirs_count;
                ReleaseSRWLockShared(&vols[vi].rwlock);
                stats_out->total_bytes += vb;
                stats_out->total_files += vf;
                stats_out->total_dirs += vd;
                out_items[n].bytes = vb;
                out_items[n].files = vf;
                out_items[n].dirs = vd;
                out_items[n].is_dir = 1;
                snprintf(out_items[n].path, sizeof(out_items[n].path), "%s", vroot);
                n++;
            }
        }
        QueryPerformanceCounter(&t1);
        stats_out->elapsed_us = (uint64_t)(((t1.QuadPart - t0.QuadPart) * 1000000LL) / freq.QuadPart);
        stats_out->item_count = n;
        return 1;
    }

    // Find matching volume
    int vi = -1;
    uint32_t target = UINT32_MAX;
    for (int i = 0; i < vol_count && i < ZRQS2_MAX_VOLUMES; ++i) {
        if (!vols[i].loaded) continue;
        AcquireSRWLockShared(&vols[i].rwlock);
        if (resolve_scope_on_vol(&vols[i], target_path, target_len, &target)) {
            vi = i;
            break;
        }
        ReleaseSRWLockShared(&vols[i].rwlock);
    }
    if (vi < 0) return 0;

    Zrqs2Volume* v = &vols[vi];
    PermCache pcache;
    memset(&pcache, 0, sizeof(pcache));
    pcache.caller_token = caller_token;
    pcache.enforce = enforce_perms;

    // Enforce caller access on the target directory AND ALL its ancestors (including volume/watch root!)
    if (enforce_perms) {
        int root_ok = (target == UINT32_MAX)
            ? perm_check_dir_node_cached(&pcache, vols, vi, UINT32_MAX)
            : perm_check_node(&pcache, vols, vi, target, 1);
        if (!root_ok) {
            ReleaseSRWLockShared(&v->rwlock);
            return -1; // Access denied!
        }
    }

    uint32_t N = v->base.hdr ? v->base.hdr->node_count : 0;
    size_t D = v->delta_len;
    size_t total_flat = (size_t)N + D;
    uint32_t* child_slot = (uint32_t*)malloc((total_flat + 1) * sizeof(uint32_t));
    // state: 0=unvisited, 1=outside/dead, 2=under target (depth known), 3=denied subtree!
    uint8_t* state = (uint8_t*)calloc(total_flat + 1, 1);
    uint8_t* depth_arr = (uint8_t*)calloc(total_flat + 1, 1);
    S2DuItem* items = NULL;
    size_t items_len = 0, items_cap = 0;
    if (!child_slot || !state || !depth_arr) {
        free(child_slot); free(state); free(depth_arr);
        ReleaseSRWLockShared(&v->rwlock);
        return 0;
    }

    // 1. Collect immediate children of `target` (depth = 1)
    for (uint32_t i = 0; i < N; ++i) {
        if (!node_is_alive_of(v, i)) { state[i] = 1; continue; }
        if (node_parent_of(v, i) == target) {
            if (items_len == items_cap) {
                size_t nc = items_cap ? items_cap * 2 : 128;
                S2DuItem* ni = (S2DuItem*)realloc(items, nc * sizeof(S2DuItem));
                if (!ni) break;
                items = ni; items_cap = nc;
            }
            uint32_t slot = (uint32_t)items_len++;
            int is_dir = node_is_dir_of(v, i);
            items[slot].node_idx = i;
            items[slot].bytes = 0;
            items[slot].files = 0;
            items[slot].dirs = 0;
            items[slot].is_dir = (uint8_t)is_dir;
            child_slot[i] = slot;
            state[i] = 2;
            depth_arr[i] = 1;
        }
    }
    for (size_t d = 0; d < D; ++d) {
        const Zrqs2DeltaNode* dn = &v->delta_nodes[d];
        size_t si = (size_t)N + d;
        if ((dn->flags & 2u) == 0 || dn->alias_base_idx != UINT32_MAX) { state[si] = 1; continue; }
        if (dn->parent_idx == target) {
            if (items_len == items_cap) {
                size_t nc = items_cap ? items_cap * 2 : 128;
                S2DuItem* ni = (S2DuItem*)realloc(items, nc * sizeof(S2DuItem));
                if (!ni) break;
                items = ni; items_cap = nc;
            }
            uint32_t slot = (uint32_t)items_len++;
            int is_dir = (dn->flags & 1u) != 0;
            items[slot].node_idx = ZRQS2_DELTA_BIT | (uint32_t)d;
            items[slot].bytes = 0;
            items[slot].files = 0;
            items[slot].dirs = 0;
            items[slot].is_dir = (uint8_t)is_dir;
            child_slot[si] = slot;
            state[si] = 2;
            depth_arr[si] = 1;
        }
    }

    // 2. O(N+D) memoized ancestry pass: assign every descendant its immediate child slot & depth from target
    uint32_t chain[160];
    uint8_t max_depth = 1;
    size_t under_files_est = 0;
    for (size_t idx_flat = 0; idx_flat < total_flat; ++idx_flat) {
        if (state[idx_flat] != 0) continue;
        int depth = 0;
        uint32_t cur = (idx_flat < N) ? (uint32_t)idx_flat : (ZRQS2_DELTA_BIT | (uint32_t)(idx_flat - N));
        uint8_t res_st = 1;
        uint32_t res_slot = 0;
        uint8_t base_d = 0;
        while (cur != UINT32_MAX && depth < 155) {
            size_t cf = (cur & ZRQS2_DELTA_BIT) ? ((size_t)N + (cur & ~ZRQS2_DELTA_BIT)) : (size_t)cur;
            if (cf >= total_flat) { res_st = 1; break; }
            if (state[cf] != 0) { res_st = state[cf]; res_slot = child_slot[cf]; base_d = depth_arr[cf]; break; }
            if (cur == target) { res_st = 1; break; }
            chain[depth++] = cur;
            cur = node_parent_of(v, cur);
        }
        for (int k = depth - 1; k >= 0; --k) {
            uint32_t ci = chain[k];
            size_t cf = (ci & ZRQS2_DELTA_BIT) ? ((size_t)N + (ci & ~ZRQS2_DELTA_BIT)) : (size_t)ci;
            state[cf] = res_st;
            child_slot[cf] = res_slot;
            if (res_st == 2) {
                uint8_t nd = (uint8_t)(base_d + (uint8_t)(depth - k));
                depth_arr[cf] = nd;
                if (nd > max_depth) max_depth = nd;
                if (!node_is_dir_of(v, ci)) under_files_est++;
            }
        }
    }

    // 3. Top-down fail-closed directory permission pruning across ALL nested depths (bounded deadline = 4s)!
    //    Any denied directory (or unchecked directory if deadline expires) is marked state=3 so NEITHER
    //    its entry NOR any nested descendant leaks into parent byte/file/dir aggregates!
    uint64_t du_deadline_ms = enforce_perms ? (GetTickCount64() + 4000ULL) : 0;
    if (enforce_perms) {
        // Bucket directory flat indices by depth (1..max_depth) for O(N) top-down traversal
        uint32_t d_counts[160] = {0};
        size_t total_dirs_under = 0;
        for (size_t idx_flat = 0; idx_flat < total_flat; ++idx_flat) {
            if (state[idx_flat] != 2) continue;
            uint32_t ni = (idx_flat < N) ? (uint32_t)idx_flat : (ZRQS2_DELTA_BIT | (uint32_t)(idx_flat - N));
            if (node_is_dir_of(v, ni) && depth_arr[idx_flat] < 160) {
                d_counts[depth_arr[idx_flat]]++;
                total_dirs_under++;
            }
        }
        uint32_t* dir_order = total_dirs_under > 0 ? (uint32_t*)malloc(total_dirs_under * sizeof(uint32_t)) : NULL;
        if (total_dirs_under > 0 && !dir_order) {
            // Fail closed on allocation failure!
            for (size_t idx_flat = 0; idx_flat < total_flat; ++idx_flat) if (state[idx_flat] == 2) state[idx_flat] = 3;
        } else if (dir_order) {
            uint32_t d_off[161] = {0};
            for (int d = 1; d <= max_depth && d < 160; ++d) d_off[d + 1] = d_off[d] + d_counts[d];
            uint32_t d_cur[160];
            memcpy(d_cur, d_off, sizeof(d_cur));
            for (size_t idx_flat = 0; idx_flat < total_flat; ++idx_flat) {
                if (state[idx_flat] != 2) continue;
                uint32_t ni = (idx_flat < N) ? (uint32_t)idx_flat : (ZRQS2_DELTA_BIT | (uint32_t)(idx_flat - N));
                uint8_t dp = depth_arr[idx_flat];
                if (node_is_dir_of(v, ni) && dp < 160) {
                    dir_order[d_cur[dp]++] = (uint32_t)idx_flat;
                }
            }
            int timed_out = 0;
            for (size_t k = 0; k < total_dirs_under; ++k) {
                size_t cf = dir_order[k];
                uint32_t ni = (cf < N) ? (uint32_t)cf : (ZRQS2_DELTA_BIT | (uint32_t)(cf - N));
                uint32_t p = node_parent_of(v, ni);
                if (p != target && p != UINT32_MAX) {
                    size_t pf = (p & ZRQS2_DELTA_BIT) ? ((size_t)N + (p & ~ZRQS2_DELTA_BIT)) : (size_t)p;
                    if (pf < total_flat && state[pf] == 3) {
                        state[cf] = 3; // Parent already denied -> prune entire subtree in O(1)!
                        continue;
                    }
                }
                if (!timed_out && (k & 63u) == 0 && GetTickCount64() >= du_deadline_ms) {
                    timed_out = 1;
                }
                if (timed_out) {
                    state[cf] = 3; // Fail closed on unverified directories after deadline!
                    continue;
                }
                char dpath[1024];
                if (zrqs2_build_path(v, ni, dpath, sizeof(dpath)) == 0 || !perm_check_dir_path(&pcache, dpath)) {
                    state[cf] = 3;
                }
            }
            free(dir_order);
        }
    }

    // 4. Accumulate ONLY authorized nodes (strictly excluding denied subtrees and explicit denied files!)
    int check_files_individually = (enforce_perms && under_files_est <= 4096);
    for (size_t idx_flat = 0; idx_flat < total_flat; ++idx_flat) {
        if (state[idx_flat] != 2) continue;
        uint32_t ni = (idx_flat < N) ? (uint32_t)idx_flat : (ZRQS2_DELTA_BIT | (uint32_t)(idx_flat - N));
        int is_dir = node_is_dir_of(v, ni);
        if (enforce_perms && !is_dir) {
            uint32_t p = node_parent_of(v, ni);
            if (p != target && p != UINT32_MAX) {
                size_t pf = (p & ZRQS2_DELTA_BIT) ? ((size_t)N + (p & ~ZRQS2_DELTA_BIT)) : (size_t)p;
                if (pf < total_flat && state[pf] != 2) continue; // Parent dir denied -> exclude file!
            }
            if (check_files_individually) {
                char fpath[4096];
                if (zrqs2_build_path(v, ni, fpath, sizeof(fpath)) == 0 || !perm_check_file_path(&pcache, fpath)) {
                    continue;
                }
            }
        }
        uint32_t slot = child_slot[idx_flat];
        if (is_dir) {
            items[slot].dirs++;
        } else {
            items[slot].files++;
            items[slot].bytes += zrqs2_node_size(v, ni);
        }
    }

    // Filter out denied top-level child directories AND denied top-level files before sorting/emitting
    size_t kept = 0;
    for (size_t i = 0; i < items_len; ++i) {
        uint32_t ni = items[i].node_idx;
        size_t cf = (ni & ZRQS2_DELTA_BIT) ? ((size_t)N + (ni & ~ZRQS2_DELTA_BIT)) : (size_t)ni;
        if (cf >= total_flat || state[cf] != 2) continue;
        if (enforce_perms && !items[i].is_dir && items[i].files == 0) continue; // Denied top-level file!
        items[kept++] = items[i];
    }
    items_len = kept;

    if (items_len > 1) qsort(items, items_len, sizeof(S2DuItem), cmp_s2_du_desc);

    uint32_t written = 0;
    for (size_t i = 0; i < items_len; ++i) {
        stats_out->total_bytes += items[i].bytes;
        stats_out->total_files += items[i].files;
        stats_out->total_dirs += items[i].dirs;
        if (written < limit) {
            out_items[written].bytes = items[i].bytes;
            out_items[written].files = items[i].files;
            out_items[written].dirs = items[i].dirs;
            out_items[written].is_dir = items[i].is_dir;
            zrqs2_build_path(v, items[i].node_idx, out_items[written].path, sizeof(out_items[written].path));
            written++;
        }
    }

    ReleaseSRWLockShared(&v->rwlock);
    free(child_slot); free(state); free(depth_arr); free(items);

    QueryPerformanceCounter(&t1);
    stats_out->elapsed_us = (uint64_t)(((t1.QuadPart - t0.QuadPart) * 1000000LL) / freq.QuadPart);
    stats_out->item_count = written;
    return 1;
}
