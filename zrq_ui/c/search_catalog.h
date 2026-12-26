#ifndef ZRQ_SEARCH_CATALOG_H
#define ZRQ_SEARCH_CATALOG_H

#include <windows.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Result row kinds (unified across Search, Recent, Preview & Context Menu)
#define REQ_KIND_FILE     0
#define REQ_KIND_DIR      1
#define REQ_KIND_APP      2  // Win32 .lnk or MSIX/UWP shell:AppsFolder\<AUMID>
#define REQ_KIND_DU_DIR   3
#define REQ_KIND_DU_FILE  4
#define REQ_KIND_SETTING  5  // ms-settings:* or Control Panel
#define REQ_KIND_SYSTEM   6  // Virtual shell folder / system tool (Recycle Bin, Device Manager, etc.)
#define REQ_KIND_CALC     7  // Inline calculator result (Enter copies to clipboard)
#define REQ_KIND_URL      8  // Explicit address only
#define REQ_KIND_CMD      9  // Direct command / path launch

// Top-level category filter pills
#define REQ_CAT_ALL       0
#define REQ_CAT_APPS      1
#define REQ_CAT_FILES     2
#define REQ_CAT_FOLDERS   3
#define REQ_CAT_SETTINGS  4

#define REQ_MAX_CATALOG   2048
#define REQ_MAX_RECENT    32

typedef struct {
    int show_recent;        // Show Recent launches/searches on empty query (default 1)
    int show_preview;       // Show right-hand Preview Pane (default 1)
    int show_calculator;    // Inline math calculator (default 1)
    int show_system_tools;  // Include System tools & virtual folders like Recycle Bin (default 1)
} ReqSearchSettings;

typedef struct {
    char name[128];
    char name_lo[128];
    char keywords_lo[192];  // Searchable synonyms (e.g. "monitor refresh resolution hdr" for Display)
    char target[512];       // .lnk path, "shell:AppsFolder\<AUMID>", "ms-settings:...", "shell:RecycleBinFolder", or exe
    char subtitle[96];      // "App", "Packaged App", "Windows Settings", "System"
    uint8_t kind;           // REQ_KIND_APP / REQ_KIND_SETTING / REQ_KIND_SYSTEM
    uint8_t sub_type;       // 0=.lnk, 1=MSIX/UWP, 2=ms-settings, 3=system/cpl
} ReqCatalogEntry;

typedef struct {
    char     display[128];
    char     target[512];
    char     subtext[160];
    uint8_t  kind;
    uint64_t last_used_unix;
} ReqRecentItem;

typedef struct {
    HBITMAP  thumb_bmp;     // Optional 32-bit Shell thumbnail for images/PDFs/videos/docs (caller/cache owns)
    int      thumb_w;
    int      thumb_h;
    char     meta_lines[512]; // Structured Shell IPropertyStore metadata (Dimensions, Artist, Author, etc.)
    char     text_body[4096]; // Plain text, OOXML (.docx/.xlsx/.pptx), or PDF text snippet
    int      is_binary;
    uint64_t file_size;
    uint32_t mtime_unix;
} ReqRichPreview;

// Settings persistence (%LOCALAPPDATA%\ZeroRequiem\search-settings.json)
void req_settings_defaults(ReqSearchSettings* s);
void req_settings_load(ReqSearchSettings* s);
void req_settings_save(const ReqSearchSettings* s);

// Recent history persistence (%LOCALAPPDATA%\ZeroRequiem\search-history.jsonl)
int  req_history_load(ReqRecentItem* items, int max_items);
void req_history_record(ReqRecentItem* items, int* count, int max_items,
                        const char* display, const char* target, const char* subtext, uint8_t kind);
void req_history_remove(ReqRecentItem* items, int* count, int idx);
void req_history_clear(ReqRecentItem* items, int* count);
void req_fmt_relative_time(uint64_t unix_ts, char* out, size_t cap);

// App + 100+ Windows Settings + System Tools catalog loader & scorer
// Per-query directory cache. Never persist visibility or change Explorer settings.
typedef struct {
    WCHAR parent[1100];
    int hidden;
} ReqVisibility;
int req_path_hidden(ReqVisibility *cache,const char *path);
int  req_catalog_builtin(ReqCatalogEntry* entries, int max_entries);
int  req_catalog_load(ReqCatalogEntry* entries, int max_entries);
int  req_catalog_match_score(const ReqCatalogEntry* e, const char* query_lo);

// Inline math calculator (returns 1 if valid expression evaluated, 0 otherwise)
int  req_eval_math(const char* expr, char* out_pretty, size_t pretty_cap, char* out_raw, size_t raw_cap);

// Direct addresses only
int  req_looks_like_url(const char* s);

// Crisp 32-bit ARGB Shell icon cache (works for MSIX/UWP shell:AppsFolder, virtual folders, .lnk, files!)
HBITMAP req_icon_cache_get(const char* target, uint8_t kind, int px_size);
void    req_icon_cache_clear(void);
void    req_draw_argb_bitmap(HDC dst, HBITMAP hbmp, int dx, int dy, int dw, int dh);

// Rich Preview loader (Shell thumbnail + IPropertyStore EXIF/audio/doc metadata + OOXML/PDF/UTF-8 text)
void req_rich_preview_free(ReqRichPreview* p);
void req_rich_preview_load(const char* target, uint8_t kind, int max_thumb_w, int max_thumb_h,
                           const char* svc_text_opt, int svc_is_bin, uint64_t svc_sz, uint32_t svc_mt,
                           ReqRichPreview* out);

#ifdef __cplusplus
}
#endif

#endif
