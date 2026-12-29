#ifndef B04_T39_NATIVE_LOOKUP_H
#define B04_T39_NATIVE_LOOKUP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Standalone read-only C11 native lookup for 0x00462600 (b04_script_path).
 *
 * Source of truth: generated/startup_lifted.c:34929-35208
 * (b04_script_path, 0x00462600-0x0046272F, 106 lifted instructions).
 *
 * Exact pure core reproduced here, with guest memory supplied through three
 * callbacks (range_ok, read8, read32) so this file has no dependency on
 * b04_probe.c, no allocation, no global mutable state and no guest writes.
 *
 * Observed record/table layout used by 0x00462600:
 *   - Table base singleton pointer at guest VA 0x005DCF9C.
 *       '#' query: base = singleton,               count = 0x2000
 *       '$' query: base = singleton + 0xA30000,    count = 0x2800
 *   - Record stride 0x518 bytes.  For index i, record_va = base + i*0x518.
 *   - Hash field is uint32 little-endian guest read at record_va + 0x08
 *     (0x004626D5 compares ebp with MEM32(edi - 0x10), where edi begins at
 *     base + 0x18 + i*0x518).
 *   - NUL-terminated path field starts at record_va + 0x18
 *     (0x004626DA passes edi = base + 0x18 + i*0x518 as ecx to 0x00414840).
 *   - The scan is a fixed-stride linear sequence, not a pointer-linked list:
 *     there is no early stop on a zero/hole record.  Every index in
 *     [0, count) is visited until a hash+path match is found.
 *   - Hash (0x00414A20 b04_path_tail_helper): uint32 sum of the query bytes
 *     before the NUL terminator (no multiplier; unsigned 8-bit values).
 *   - Compare (0x00414840 b04_path_compare): exact equality of two non-empty
 *     NUL-terminated byte strings, returning 1 only for a byte-identical
 *     match (it returns 0 for NULL/empty input or any difference).
 *   - A stored hash is only a filter.  Distinct paths with the same byte-sum
 *     hash (hash collisions) are all visited in index order and resolved by
 *     the path comparison.
 *   - On a hit the lifted function returns base + i*0x518 in eax
 *     (0x00462703), i.e. the record base, not the path field address.
 *   - On a miss or rejected prefix it returns 0 (0x004626F6 / 0x0046271A /
 *     0x00462725).
 *
 * Fail-closed boundaries (return 0, non-OK status):
 *   - NULL/invalid callbacks or arguments.
 *   - Query pointer NULL/unmapped, or table/global/record field unmapped.
 *   - Query/path needing 0x80 or more bytes before NUL.  The lifted body has
 *     a 0x80-byte frame buffer (memset 0x80 at 0x0046264D) and copies strlen
 *     bytes without a bound; paths >= 0x80 would overflow the original frame.
 *   - Any raw '/' or '[' byte in the query path.  At 0x00462687 the lifted
 *     body calls 0x00438A40 b04_save_file_scan(query, 0), which enters a
 *     side-effecting path when '[' is present; at 0x00462693 it calls
 *     0x004D1A93 _mbsstr(query, "/"), and on a slash calls 0x00462390
 *     b04_save_record_full, which mutates save records.  This module has no
 *     write callbacks, so those branches decline.  Treating raw bytes is
 *     conservative for multibyte text: it can only decline more often and
 *     hand control back to the guest implementation.
 *   - 0x005DCF9C == 0: 0x00463550 would allocate/initialize the singleton;
 *     this module cannot allocate, so it declines.
 *   - Base/count arithmetic that would wrap the 32-bit guest address space.
 *   - Record count above the configured chain bound (default/max 0x2800).
 */

enum {
    T39_NL_SINGLETON_VA = 0x005DCF9Cu,
    T39_NL_DOLLAR_TABLE_OFFSET = 0xA30000u,
    T39_NL_HASH_COUNT = 0x2000u,
    T39_NL_DOLLAR_COUNT = 0x2800u,
    T39_NL_RECORD_STRIDE = 0x518u,
    T39_NL_RECORD_HASH_OFFSET = 0x08u,
    T39_NL_RECORD_PATH_OFFSET = 0x18u,
    T39_NL_PATH_CAP = 0x80u,
    T39_NL_PATH_MAX = 0x7Fu,
    T39_NL_MAX_CHAIN = 0x2800u
};

typedef struct T39NlMemory {
    void *ctx;
    /* Nonzero when [va, va + size) is readable guest memory.  The module
     * never calls read8/read32 unless this callback accepted the access. */
    int (*range_ok)(void *ctx, uint32_t va, uint32_t size);
    uint8_t (*read8)(void *ctx, uint32_t va);
    uint32_t (*read32)(void *ctx, uint32_t va);
} T39NlMemory;

typedef struct T39NlConfig {
    /* 0 selects T39_NL_MAX_CHAIN.  Values above T39_NL_MAX_CHAIN are
     * rejected with T39_NL_ERR_CHAIN_LIMIT. */
    uint32_t max_chain;
} T39NlConfig;

typedef enum T39NlStatus {
    T39_NL_OK = 0,
    T39_NL_ERR_ARGUMENT,
    T39_NL_ERR_UNMAPPED,
    T39_NL_ERR_OVERFLOW,
    T39_NL_ERR_PATH_LIMIT,
    T39_NL_ERR_CHAIN_LIMIT,
    T39_NL_ERR_UNSUPPORTED
} T39NlStatus;

typedef struct T39NlResult {
    T39NlStatus status;
    int found;                  /* 1 on a verified record hit, else 0 */
    uint32_t record_va;         /* table_base + index*0x518 when found */
    uint32_t record_index;      /* matching index when found */
    uint32_t hash;              /* byte-sum hash of the accepted query path */
    uint32_t entries_scanned;   /* record hash fields read before stop/error */
    uint32_t hash_matches;      /* stored hash == query hash comparisons */
} T39NlResult;

const char *t39_nl_status_name(T39NlStatus status);

/*
 * Hash a guest NUL-terminated path with the exact 0x00414A20 byte-sum loop.
 * Scans at most T39_NL_PATH_CAP bytes; a missing NUL returns PATH_LIMIT.
 * On success *out_hash is the uint32 sum (0 for an empty string).
 */
T39NlStatus t39_nl_path_hash_va(const T39NlMemory *mem, uint32_t path_va,
                                uint32_t *out_hash);

/*
 * Compare two guest NUL-terminated paths with the exact 0x00414840 result:
 * *out_equal is 1 only when both strings are non-empty and byte-identical,
 * otherwise 0.  Each string is bounded to T39_NL_PATH_CAP bytes.
 */
T39NlStatus t39_nl_path_compare_va(const T39NlMemory *mem, uint32_t a_va,
                                   uint32_t b_va, int *out_equal);

/*
 * Scan a table without the 0x462600 prefix/side-effect wrapper.
 * `path` is host memory, path_len bytes, non-empty and without NUL bytes
 * (must be < T39_NL_PATH_CAP).  Returns 1 when a record matched (and fills
 * out), 0 on miss or any fail-closed rejection (inspect out->status).
 * out may be NULL when only the hit/miss return value is needed.
 */
int t39_nl_lookup_table(const T39NlMemory *mem, uint32_t table_base,
                        uint32_t count, const uint8_t *path,
                        uint32_t path_len, const T39NlConfig *config,
                        T39NlResult *out);

/*
 * Native replacement entry for 0x00462600's read-only lookup core.
 * Returns the matching record VA (base + index*0x518), or 0 on miss,
 * unsupported side-effect branch, or any fail-closed memory/bound error.
 * out may be NULL; when supplied it always receives the status/accounting.
 * The singleton pointer at 0x005DCF9C is read through the memory callbacks;
 * if it is zero the original 0x463550 allocator/init would run, so this
 * module declines with T39_NL_ERR_UNSUPPORTED.
 */
uint32_t t39_nl_script_path_462600(const T39NlMemory *mem, uint32_t query_va,
                                   const T39NlConfig *config,
                                   T39NlResult *out);

#ifdef __cplusplus
}
#endif

#endif /* B04_T39_NATIVE_LOOKUP_H */
