#ifndef ZRQS2_ENGINE_H
#define ZRQS2_ENGINE_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZRQS2_MAGIC          "ZRQS2\0\0"
#define ZRQS2_VERSION        2u
#define ZRQS2_MAX_VOLUMES    26
#define ZRQS2_DELTA_BIT      0x80000000u
#define ZRQS2_NF_NAME_MASK   0x1FFFFFFFu
#define ZRQS2_NF_IS_DIR      0x20000000u
#define ZRQS2_NF_IS_LNK      0x40000000u
#define ZRQS2_NF_HIDDEN      0x80000000u

#define ZRQS2_MODE_RAW_MFT   1u
#define ZRQS2_MODE_USN_ENUM  2u
#define ZRQS2_MODE_DIR_WALK  3u

#pragma pack(push, 1)
typedef struct {
    char     magic[8];
    uint32_t version;
    uint8_t  drive;
    uint8_t  mode;
    uint16_t reserved0;
    uint64_t journal_id;
    int64_t  saved_usn;
    uint64_t created_unix;
    uint32_t node_count;
    uint32_t unique_names;
    uint32_t big_size_count;
    uint32_t frn_count;
    uint64_t name_bytes_len;
    uint64_t total_files;
    uint64_t total_dirs;
    uint64_t total_bytes;
    uint64_t off_char_mask;
    uint64_t off_name_off;
    uint64_t off_name_bytes;
    uint64_t off_post_off;
    uint64_t off_post_nodes;
    uint64_t off_parent_idx;
    uint64_t off_name_flags;
    uint64_t off_size_u32;
    uint64_t off_mtime_u32;
    uint64_t off_big_sizes;
    uint64_t off_frn_sorted;
    uint64_t total_file_bytes;
    uint8_t  pad[72]; // pad header to exact 256 bytes
} Zrqs2Header;

typedef struct {
    uint32_t node_idx;
    uint32_t pad;
    uint64_t size;
} Zrqs2BigSize;

typedef struct {
    uint32_t frn_lo;
    uint32_t node_idx;
} Zrqs2FrnPair;
#pragma pack(pop)

// Builder staging input record (freed immediately once ZRQS2 mmap is written & mapped!)
typedef struct {
    uint64_t frn;
    uint64_t parent_frn;
    uint64_t size;
    uint32_t mtime;
    uint32_t name_off;
    uint16_t name_len;
    uint8_t  flags; // bit0=is_dir, bit1=alive, bit2=is_lnk, bit3=hidden
    uint8_t  pad;
} Zrqs2StageNode;

typedef struct {
    char*  data;
    size_t len;
    size_t cap;
} Zrqs2Arena;

typedef struct {
    uint64_t frn;
    uint64_t size;
    uint32_t parent_idx;     // base idx, ZRQS2_DELTA_BIT|d, or UINT32_MAX (root)
    uint32_t alias_base_idx; // UINT32_MAX if new node; else base idx this rename replaces
    uint32_t name_off;
    uint32_t char_mask;
    uint32_t mtime;
    uint16_t name_len;
    uint8_t  flags;          // bit0=is_dir, bit1=alive, bit2=is_lnk, bit3=hidden
    uint8_t  pad;
} Zrqs2DeltaNode;

typedef struct {
    uint32_t base_idx;
    uint32_t new_parent_idx;
    uint32_t new_name_off;
    uint16_t new_name_len;
    uint8_t  has_name;
    uint8_t  has_parent;
    uint8_t  has_meta;
    uint8_t  alive;
    uint16_t pad;
    uint64_t new_size;
    uint32_t new_mtime;
    uint32_t pad2;
} Zrqs2BaseOverride;

typedef struct {
    uint64_t key;
    uint32_t val; // node_idx + 1 (0 = empty; stores base idx or ZRQS2_DELTA_BIT|d + 1 -> actually use val_set!)
    uint32_t occupied;
} Zrqs2U64Slot;

typedef struct {
    Zrqs2U64Slot* slots;
    size_t mask;
    size_t count;
} Zrqs2U64Map;

typedef struct {
    HANDLE h_file;
    HANDLE h_map;
    const uint8_t* view;
    size_t view_bytes;
    const Zrqs2Header* hdr;
    const uint32_t* char_mask;
    const uint32_t* name_off;
    const char*     name_bytes;
    const uint32_t* post_off;
    const uint32_t* post_nodes;
    const uint32_t* parent_idx;
    const uint32_t* name_flags;
    const uint32_t* size_u32;
    const uint32_t* mtime_u32;
    const Zrqs2BigSize* big_sizes;
    const Zrqs2FrnPair* frn_sorted;
} Zrqs2Mapped;

typedef struct {
    char drive;
    char root_prefix[260]; // normally "X:\", or custom dir root for isolated benchmarks/tests
    uint8_t mode;
    uint8_t loaded;
    uint8_t stop_watch;
    uint8_t needs_compact;
    SRWLOCK rwlock;
    HANDLE h_vol_query;
    HANDLE h_watch_thread;
    DWORD bytes_per_sector;
    DWORD bytes_per_cluster;
    DWORD bytes_per_record;
    uint64_t journal_id;
    int64_t  next_usn;
    char snapshot_path[512];

    // File-backed read-only mmap base (0 MiB private commit!)
    Zrqs2Mapped base;

    // Compact private mutable delta overlay
    uint8_t* tombstones;
    size_t   tombstone_bytes;

    Zrqs2DeltaNode* delta_nodes;
    size_t delta_len;
    size_t delta_cap;
    Zrqs2Arena delta_arena;

    Zrqs2BaseOverride* overrides;
    size_t ov_mask;
    size_t ov_count;

    Zrqs2U64Map delta_frn_map; // FRN -> unified node_idx for newly created/modified entries

    // Authoritative live counters
    uint64_t files_count;
    uint64_t dirs_count;
    uint64_t total_bytes;
    uint64_t live_updates;
    uint64_t compactions;
    uint64_t rollovers;
} Zrqs2Volume;

typedef struct {
    uint8_t  drive_lo;
    uint8_t  files_only;
    uint8_t  dirs_only;
    uint8_t  boost_apps;
    uint8_t  sort_mode;
    const struct SearchExclusions *exclusions;
    uint8_t  enforce_perms;
    HANDLE   caller_token;   // Impersonation token for kernel NTFS ACL filtering (NULL = no impersonation)
    uint32_t limit;
    uint32_t offset;
    uint64_t min_size;
    uint64_t max_size;       // 0 = unbounded
    uint32_t min_mtime;      // 0 = unbounded
    uint32_t max_mtime;      // 0 = unbounded
    char     scope[512];
    char     exts[8][24];
    size_t   ext_lens[8];
    int      n_exts;
    uint8_t  toks[8][128];
    size_t   tok_lens[8];
    uint32_t tok_masks[8];
    int      n_toks;
    int      primary_tok;
    char     content_needle[128];
    size_t   content_len;
} Zrqs2QuerySpec;

typedef struct {
    uint64_t score;
    uint64_t size;
    uint32_t mtime;
    int      vol_idx;
    uint32_t node_idx;
    uint8_t  is_dir;
    char     path[4096];
    char     snippet[192];
} Zrqs2Hit;

typedef struct {
    uint64_t total_entries;
    uint64_t matched_total;
    uint64_t denied_count;
    uint64_t content_scanned;
    uint64_t elapsed_us;
    uint32_t hit_count;
    uint32_t auth_denied;
} Zrqs2QueryStats;

typedef struct {
    uint64_t bytes;
    uint64_t files;
    uint64_t dirs;
    uint8_t  is_dir;
    char     path[1024];
} Zrqs2DuEntry;

typedef struct {
    uint64_t total_bytes;
    uint64_t total_files;
    uint64_t total_dirs;
    uint64_t elapsed_us;
    uint32_t item_count;
} Zrqs2DuStats;

// Core helpers & strict security primitives
void zrqs2_init_tables(void);
void zrqs2_set_snapshot_security(int elevated_only, const char* owner_sid);
int  zrqs2_ensure_secure_dir(const char* dir_path, int elevated_only, const char* owner_sid);
int  zrqs2_token_is_usable_impersonation(HANDLE tok);
uint32_t zrqs2_char_mask(const uint8_t* s, size_t n);
int zrqs2_contains_ci(const uint8_t* hay, size_t hlen, const uint8_t* needle_lo, size_t nlen);
int zrqs2_eq_ci(const uint8_t* a, size_t alen, const uint8_t* b_lo, size_t blen);
int zrqs2_starts_ci(const uint8_t* hay, size_t hlen, const uint8_t* pref_lo, size_t plen);

// Arena / builder
int zrqs2_arena_init(Zrqs2Arena* a, size_t cap);
uint32_t zrqs2_arena_push(Zrqs2Arena* a, const char* s, size_t n);

// Build compacted ZRQS2 file from staging arrays (prunes orphans & root $-metafiles, interns unique basenames,
// builds char_mask + CSR postings + sorted FRN table, streams atomically to `snap_path`).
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
);

// Map/unmap ZRQS2 snapshot into a Zrqs2Volume
int zrqs2_map_snapshot(Zrqs2Volume* v, const char* snap_path);
void zrqs2_unmap_volume(Zrqs2Volume* v);

// Directory walker builder (for ReFS V:, FAT/exFAT/removable drives, or unprivileged tests)
int zrqs2_build_from_dirwalk(
    const char* root_dir,
    char drive,
    const char* snap_path,
    uint64_t* out_entries
);

// Live delta overlay operations (caller holds exclusive rwlock)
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
);
int zrqs2_vol_apply_delete(Zrqs2Volume* v, uint64_t frn);
int zrqs2_vol_apply_path_upsert(
    Zrqs2Volume* v,
    const char* rel_path_utf8,
    uint8_t is_dir,
    uint64_t size,
    uint32_t mtime
);
int zrqs2_vol_apply_path_delete(Zrqs2Volume* v, const char* rel_path_utf8);
int zrqs2_vol_apply_path_rename(Zrqs2Volume* v, const char* old_rel, const char* new_rel);

// Compact base + delta into a fresh atomic ZRQS2 snapshot and remap
int zrqs2_vol_compact(Zrqs2Volume* v);

// Path reconstruction, lookup & permission-aware query / DU / preview
size_t zrqs2_build_path(const Zrqs2Volume* v, uint32_t node_idx, char* out, size_t cap);
uint64_t zrqs2_node_size(const Zrqs2Volume* v, uint32_t node_idx);
uint32_t zrqs2_node_mtime(const Zrqs2Volume* v, uint32_t node_idx);
uint64_t zrqs2_volume_private_bytes(const Zrqs2Volume* v);
uint64_t zrqs2_volume_mapped_bytes(const Zrqs2Volume* v);

void zrqs2_query_volumes(
    Zrqs2Volume* vols,
    int vol_count,
    const Zrqs2QuerySpec* spec,
    Zrqs2Hit* out_hits,
    uint32_t max_out,
    Zrqs2QueryStats* stats_out
);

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
);

// Permission-aware file metadata + bounded text preview (never opens files as SYSTEM)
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
);

#ifdef __cplusplus
}
#endif

#endif
