#ifndef ZRQ_PROTO_H
#define ZRQ_PROTO_H

#include <stdint.h>
#include <stddef.h>

#define ZRQ_DEFAULT_PIPE_NAME "\\\\.\\pipe\\zrq-find"
#define ZRQ_PIPE_NAME ZRQ_DEFAULT_PIPE_NAME

// Wire opcodes (v1 opcodes 1..4 remain 100% backward-compatible)
#define ZRQ_OP_QUERY      1u
#define ZRQ_OP_DU         2u
#define ZRQ_OP_STATUS     3u
#define ZRQ_OP_REINDEX    4u
#define ZRQ_OP_QUERY_V2   6u
#define ZRQ_OP_PREVIEW    7u
#define ZRQ_OP_STATUS_V2  8u
#define ZRQ_OP_JSON_API   9u

#define ZRQ_ST_OK         0u
#define ZRQ_ST_INDEXING   1u
#define ZRQ_ST_ERR        2u
#define ZRQ_ST_DENIED     3u
#define ZRQ_ST_BUSY       4u

#define ZRQ_QFLAG_FILES_ONLY   1u
#define ZRQ_QFLAG_DIRS_ONLY    2u
#define ZRQ_QFLAG_BOOST_APPS   4u
#define ZRQ_QFLAG_CONTENT_ONLY 8u

#define ZRQ_SORT_RELEVANCE  0u
#define ZRQ_SORT_SIZE_DESC  1u
#define ZRQ_SORT_DATE_DESC  2u
#define ZRQ_SORT_NAME_ASC   3u
#define ZRQ_SORT_PATH_ASC   4u

#define ZRQ_MAX_REQ_BYTES   8192u
#define ZRQ_MAX_QUERY_BYTES (ZRQ_MAX_REQ_BYTES+32768u)
#define ZRQ_QFLAG_EXCLUSIONS 0x80u
#define ZRQ_MAX_RESP_BYTES  (512u * 1024u)

static inline void zrq_put_u16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void zrq_put_u32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void zrq_put_u64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)((v >> (i * 8)) & 0xFFu);
}

static inline uint16_t zrq_get_u16(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t zrq_get_u32(const uint8_t* p) {
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static inline uint64_t zrq_get_u64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= ((uint64_t)p[i] << (i * 8));
    return v;
}

#ifdef _WIN32
#include <windows.h>

static inline const char* zrq_resolve_pipe_name(char* buf, size_t cap) {
    if (buf && cap >= 32) {
        DWORD n = GetEnvironmentVariableA("ZRQ_FIND_PIPE", buf, (DWORD)cap);
        if (n > 0 && n < cap && strncmp(buf, "\\\\.\\pipe\\", 9) == 0) {
            return buf;
        }
    }
    return ZRQ_DEFAULT_PIPE_NAME;
}

static inline int zrq_read_exact(HANDLE h, uint8_t* buf, uint32_t n) {
    uint32_t got = 0;
    while (got < n) {
        DWORD br = 0;
        if (!ReadFile(h, buf + got, n - got, &br, NULL) || br == 0) return 0;
        got += (uint32_t)br;
    }
    return 1;
}

static inline int zrq_write_exact(HANDLE h, const uint8_t* buf, uint32_t n) {
    uint32_t sent = 0;
    while (sent < n) {
        DWORD bw = 0;
        if (!WriteFile(h, buf + sent, n - sent, &bw, NULL) || bw == 0) return 0;
        sent += (uint32_t)bw;
    }
    return 1;
}

static inline int zrq_pipe_transact_named(
    const char* pipe_name,
    const uint8_t* req, uint32_t req_len,
    uint8_t* resp_buf, uint32_t resp_cap, uint32_t* resp_len_out
) {
    if (!pipe_name || !req || req_len == 0 || req_len > ZRQ_MAX_QUERY_BYTES || !resp_buf || !resp_len_out) return -1;
    *resp_len_out = 0;

    HANDLE hp = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 3; ++attempt) {
        hp = CreateFileA(
            pipe_name,
            GENERIC_READ | GENERIC_WRITE,
            0,
            NULL,
            OPEN_EXISTING,
            SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION,
            NULL
        );
        if (hp != INVALID_HANDLE_VALUE) break;
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            if (!WaitNamedPipeA(pipe_name, 1500)) return -2;
        } else {
            return -3;
        }
    }
    if (hp == INVALID_HANDLE_VALUE) return -3;

    uint8_t hdr[4];
    zrq_put_u32(hdr, req_len);
    if (!zrq_write_exact(hp, hdr, 4) || !zrq_write_exact(hp, req, req_len)) {
        CloseHandle(hp);
        return -4;
    }
    if (!zrq_read_exact(hp, hdr, 4)) {
        CloseHandle(hp);
        return -5;
    }
    uint32_t rlen = zrq_get_u32(hdr);
    if (rlen == 0 || rlen > resp_cap || rlen > ZRQ_MAX_RESP_BYTES) {
        CloseHandle(hp);
        return -6;
    }
    if (!zrq_read_exact(hp, resp_buf, rlen)) {
        CloseHandle(hp);
        return -7;
    }
    CloseHandle(hp);
    *resp_len_out = rlen;
    return 0;
}

static inline int zrq_pipe_transact(
    const uint8_t* req, uint32_t req_len,
    uint8_t* resp_buf, uint32_t resp_cap, uint32_t* resp_len_out
) {
    char pbuf[128];
    const char* pname = zrq_resolve_pipe_name(pbuf, sizeof(pbuf));
    return zrq_pipe_transact_named(pname, req, req_len, resp_buf, resp_cap, resp_len_out);
}
#endif

#endif
