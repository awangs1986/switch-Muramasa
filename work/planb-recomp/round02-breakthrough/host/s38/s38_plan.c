#include "s38_plan.h"

#include <string.h>

/*
 * Stage 38 plan reader.
 *
 * The blob is read bytewise in little-endian order, so no unaligned access or
 * host-endian assumption is made. s38_open() validates every header and record
 * invariant in one pass plus the payload CRC32. Once open, s38_find() is a
 * read-only O(log n) lookup over the borrowed immutable blob; it deliberately
 * does not rescan the table or recompute the CRC. Consequently, callers must
 * never modify the blob while a plan refers to it and must reopen after every
 * source-generation change.
 *
 * This module is only a lookup tool for trusted shadow plans. It does not
 * evaluate scripts, write memory, or replace the engine's original function.
 * The caller must execute the original function and compare the original
 * result. CRC32 detects accidental corruption but is not authentication.
 */

#define S38_HEADER_BYTES          64u
#define S38_PLAN_VERSION          1u
#define S38_ROW_BYTES             24u
#define S38_MIN_SOURCE_SIZE       1u
#define S38_MAX_SOURCE_SIZE       16777216u
#define S38_MIN_RECORDS           1u
#define S38_MAX_RECORDS           262144u
#define S38_MAX_CONTEXT           65535u
#define S38_KIND_FIRST            1u
#define S38_KIND_LAST             4u
#define S38_CRC32_POLY_REFLECTED  0xEDB88320u

static uint16_t s38_read_u16le(const uint8_t *p)
{
    uint32_t value;

    value = ((uint32_t)p[0]) |
            ((uint32_t)p[1] << 8);
    return (uint16_t)value;
}

static uint32_t s38_read_u32le(const uint8_t *p)
{
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* Standard reflected IEEE CRC32: init 0xFFFFFFFF, final xor 0xFFFFFFFF. */
static uint32_t s38_crc32_payload(const uint8_t *data, size_t length)
{
    uint32_t crc;
    size_t i;
    unsigned bit;

    crc = 0xFFFFFFFFu;
    for (i = 0; i < length; ++i) {
        crc ^= (uint32_t)data[i];
        for (bit = 0; bit < 8u; ++bit) {
            if ((crc & 1u) != 0u) {
                crc = (crc >> 1) ^ S38_CRC32_POLY_REFLECTED;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static void s38_decode_row(const uint8_t *p, S38Row *row)
{
    row->kind = s38_read_u32le(p + 0);
    row->start = s38_read_u32le(p + 4);
    row->limit = s38_read_u32le(p + 8);
    row->context = s38_read_u32le(p + 12);
    row->stop = s38_read_u32le(p + 16);
    row->result = s38_read_u32le(p + 20);
}

/* Compare (kind, start, limit, context) from arguments against row's key. */
static int s38_compare_key(uint32_t kind, uint32_t start, uint32_t limit,
                           uint32_t context, const S38Row *row)
{
    if (kind < row->kind) {
        return -1;
    }
    if (kind > row->kind) {
        return 1;
    }
    if (start < row->start) {
        return -1;
    }
    if (start > row->start) {
        return 1;
    }
    if (limit < row->limit) {
        return -1;
    }
    if (limit > row->limit) {
        return 1;
    }
    if (context < row->context) {
        return -1;
    }
    if (context > row->context) {
        return 1;
    }
    return 0;
}

int s38_open(S38Plan *out, const uint8_t *blob, size_t size, uint32_t abi,
             uint32_t source_size, const uint8_t live_sha[32])
{
    uint16_t version;
    uint16_t header_bytes;
    uint32_t header_abi;
    uint32_t header_source_size;
    uint32_t count;
    uint32_t stride;
    uint32_t payload_bytes;
    uint32_t expected_payload;
    uint32_t stored_crc;
    uint32_t computed_crc;
    uint32_t i;
    int have_previous;
    S38Row previous;
    S38Row row;

    if (out == NULL) {
        return 0;
    }
    memset(out, 0, sizeof(*out));

    if (blob == NULL || live_sha == NULL) {
        return 0;
    }
    if (size < (size_t)S38_HEADER_BYTES) {
        return 0;
    }

    /* Fixed ASCII magic "S38B" at bytes 0..3. */
    if ((uint32_t)blob[0] != 0x53u || (uint32_t)blob[1] != 0x33u ||
        (uint32_t)blob[2] != 0x38u || (uint32_t)blob[3] != 0x42u) {
        return 0;
    }

    version = s38_read_u16le(blob + 4);
    if (version != (uint16_t)S38_PLAN_VERSION) {
        return 0;
    }
    header_bytes = s38_read_u16le(blob + 6);
    if (header_bytes != (uint16_t)S38_HEADER_BYTES) {
        return 0;
    }

    /* ABI binding: caller's ABI must be non-zero and match the header. */
    if (abi == 0u) {
        return 0;
    }
    header_abi = s38_read_u32le(blob + 8);
    if (header_abi != abi) {
        return 0;
    }

    /* Complete-source size binding, including header's permitted range. */
    if (source_size < S38_MIN_SOURCE_SIZE ||
        source_size > S38_MAX_SOURCE_SIZE) {
        return 0;
    }
    header_source_size = s38_read_u32le(blob + 12);
    if (header_source_size != source_size) {
        return 0;
    }

    count = s38_read_u32le(blob + 16);
    if (count < S38_MIN_RECORDS || count > S38_MAX_RECORDS) {
        return 0;
    }
    stride = s38_read_u32le(blob + 20);
    if (stride != S38_ROW_BYTES) {
        return 0;
    }

    payload_bytes = s38_read_u32le(blob + 24);
    expected_payload = count * S38_ROW_BYTES; /* bounded by count limit */
    if (payload_bytes != expected_payload) {
        return 0;
    }

    /* Exact total size rejects both truncation and trailing bytes. */
    if (size != (size_t)S38_HEADER_BYTES + (size_t)payload_bytes) {
        return 0;
    }

    /* External trust anchor: compare, but never compute, the live digest. */
    if (memcmp(blob + 32, live_sha, (size_t)32u) != 0) {
        return 0;
    }

    /* Detect any corruption across the entire payload. */
    stored_crc = s38_read_u32le(blob + 28);
    computed_crc = s38_crc32_payload(blob + (size_t)S38_HEADER_BYTES,
                                     (size_t)payload_bytes);
    if (computed_crc != stored_crc) {
        return 0;
    }

    /* Validate every record and require strict ascending unique keys. */
    have_previous = 0;
    for (i = 0u; i < count; ++i) {
        const uint8_t *record_ptr;

        record_ptr = blob + (size_t)S38_HEADER_BYTES +
                     (size_t)i * (size_t)S38_ROW_BYTES;
        s38_decode_row(record_ptr, &row);

        if (row.kind < S38_KIND_FIRST || row.kind > S38_KIND_LAST) {
            return 0;
        }
        if (!(row.start < row.stop &&
              row.stop <= row.limit &&
              row.limit <= source_size)) {
            return 0;
        }
        if (row.context > S38_MAX_CONTEXT) {
            return 0;
        }

        /*
         * The key excludes stop and result. Comparison is unsigned and must
         * be strictly increasing, so equal keys are rejected even if their
         * stop/result values differ.
         */
        if (have_previous != 0 &&
            s38_compare_key(previous.kind, previous.start, previous.limit,
                            previous.context, &row) >= 0) {
            return 0;
        }
        previous = row;
        have_previous = 1;

        /* row.result is an unconstrained raw uint32_t value by design. */
    }

    out->records = blob + (size_t)S38_HEADER_BYTES;
    out->count = count;
    out->source_size = source_size;
    out->engine_abi = abi;
    return 1;
}

int s38_find(const S38Plan *plan, uint32_t kind, uint32_t start,
             uint32_t limit, uint32_t context, S38Row *out)
{
    uint32_t lo;
    uint32_t hi;

    if (out == NULL) {
        return 0;
    }
    memset(out, 0, sizeof(*out));

    if (plan == NULL || plan->records == NULL) {
        return 0;
    }
    if (plan->count < S38_MIN_RECORDS || plan->count > S38_MAX_RECORDS) {
        return 0;
    }
    if (plan->engine_abi == 0u) {
        return 0;
    }
    if (plan->source_size < S38_MIN_SOURCE_SIZE ||
        plan->source_size > S38_MAX_SOURCE_SIZE) {
        return 0;
    }

    /* Reject query keys that no valid record can have. */
    if (kind < S38_KIND_FIRST || kind > S38_KIND_LAST) {
        return 0;
    }
    if (context > S38_MAX_CONTEXT) {
        return 0;
    }
    if (limit > plan->source_size || !(start < limit)) {
        return 0;
    }

    /*
     * O(log n) search. No CRC recomputation, record scan, allocation, or
     * blob mutation occurs here; strict ordering was established by open.
     */
    lo = 0u;
    hi = plan->count;
    while (lo < hi) {
        uint32_t mid;
        const uint8_t *record_ptr;
        S38Row row;
        int cmp;

        mid = lo + ((hi - lo) / 2u);
        record_ptr = plan->records +
                     (size_t)mid * (size_t)S38_ROW_BYTES;
        s38_decode_row(record_ptr, &row);

        cmp = s38_compare_key(kind, start, limit, context, &row);
        if (cmp == 0) {
            out->kind = row.kind;
            out->start = row.start;
            out->limit = row.limit;
            out->context = row.context;
            out->stop = row.stop;
            out->result = row.result;
            return 1;
        }
        if (cmp < 0) {
            hi = mid;
        } else {
            lo = mid + 1u;
        }
    }

    return 0;
}
