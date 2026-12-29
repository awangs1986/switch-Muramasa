#ifndef S38_PLAN_H
#define S38_PLAN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * S38Plan is a read-only, borrowed view of a validated S38 stage-38 v1 blob.
 *
 * Lifecycle and restrictions:
 * - Populate an S38Plan only with s38_open(). Its fields are implementation
 *   details and must not be modified by callers.
 * - s38_open() borrows the blob; it allocates nothing and copies no records.
 *   The blob must remain alive and byte-for-byte unchanged while the plan is
 *   in use. Reopen with s38_open() after any source-generation change, or if
 *   the blob might have changed.
 * - A plan is only a shadow lookup candidate. It never executes script code,
 *   writes game memory, or replaces engine behavior. The caller must still
 *   run the original function and compare its result. Dynamic objects, writes,
 *   events, and destruction must always go through the engine.
 * - Only structural invariants are checked. The blob must come from a trusted
 *   producer; the CRC32 is error detection only, and the caller supplies the
 *   already-verified live source SHA-256. No SHA-256 is computed here.
 * - The blob contains no source text or paths. Record kind identifies the
 *   producing boundary category:
 *     1 = block boundary, 2 = nested marker, 3 = pure scan-only subrange,
 *     4 = read-only boundary only. "result" is an opaque raw numeric
 *     classification; it must never be interpreted as an address or text.
 * - Record keys (kind, start, limit, context) are strictly unsigned-sorted.
 */
typedef struct S38Plan {
    const uint8_t *records; /* borrowed pointer to the first 24-byte record */
    uint32_t count;         /* validated record count */
    uint32_t source_size;   /* validated complete-source size in bytes */
    uint32_t engine_abi;    /* validated non-zero engine ABI */
} S38Plan;

/* One decoded plan record. Fields are host-order uint32_t values. */
typedef struct S38Row {
    uint32_t kind;
    uint32_t start;
    uint32_t limit;
    uint32_t context;
    uint32_t stop;
    uint32_t result;
} S38Row;

/*
 * Validate a complete v1 plan blob and bind it to abi, source_size, and the
 * caller-verified live_sha (32 bytes). Returns 1 on success. On any failure,
 * returns 0 and zeroes *out (if out is non-NULL). On success, *out borrows
 * blob and is valid only while blob remains alive and unmodified.
 */
int s38_open(S38Plan *out, const uint8_t *blob, size_t size, uint32_t abi,
             uint32_t source_size, const uint8_t live_sha[32]);

/*
 * Look up the unique record with key (kind, start, limit, context) using
 * O(log n) binary search. Returns 1 and fills *out when found. Returns 0 and
 * zeroes *out when not found or on invalid arguments. This function performs
 * no CRC or full-table check; plan must have been created by s38_open().
 */
int s38_find(const S38Plan *plan, uint32_t kind, uint32_t start,
             uint32_t limit, uint32_t context, S38Row *out);

#ifdef __cplusplus
}
#endif

#endif /* S38_PLAN_H */
