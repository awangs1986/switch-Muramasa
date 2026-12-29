#ifndef B04_T32_SCAN_INDEX_H
#define B04_T32_SCAN_INDEX_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { T32_MAX_BYTES = 4 << 20, T32_MAX_RECORDS = 1024,
       T32_MIN_SKIP = 32, T32_MAX_SKIP = 32768, T32_KEY = 8 };

typedef struct {
    const uint8_t *bytes;
    uint32_t length;
    uint32_t offset;
} B04T32Record;

typedef struct {
    B04T32Record rows[T32_MAX_RECORDS];
    uint32_t count;
} B04T32Index;

static uint32_t t32_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int t32_is_begin(const uint8_t *p)
{
    return !memcmp(p, "begin:", 6) && (p[6] == ' ' || p[6] == '\t' ||
           p[6] == '\r' || p[6] == '\n' ||
           (p[6] == 0x81 && p[7] == 0x40));
}

/* The caller owns the immutable image for the life of the index. Reject all
 * records if any one cannot prove it encodes the first valid match. */
static int t32_index_read(B04T32Index *idx, const uint8_t *p, size_t n)
{
    idx->count = 0;
    if (!p || n < 12 || n > T32_MAX_BYTES || memcmp(p, "T32BSI01", 8)) return 0;
    uint32_t count = t32_u32(p + 8);
    if (!count || count > T32_MAX_RECORDS) return 0;
    size_t at = 12;
    for (uint32_t i = 0; i < count; ++i) {
        if (n - at < 8) return 0;
        uint32_t offset = t32_u32(p + at), length = t32_u32(p + at + 4);
        at += 8;
        if (offset < T32_MIN_SKIP || offset > T32_MAX_SKIP ||
            length != offset + 8 || length > n - at) return 0;
        const uint8_t *data = p + at;
        if (data[0] != '{' || !t32_is_begin(data + offset)) return 0;
        if (i && memcmp(idx->rows[i-1].bytes, data, T32_KEY) > 0) return 0;
        for (uint32_t j = 0; j < offset; ++j) {
            if (data[j] == 'b' && t32_is_begin(data + j)) return 0;
        }
        idx->rows[i] = (B04T32Record){data, length, offset};
        at += length;
    }
    if (at != n) return 0;
    idx->count = count;
    return 1;
}

/* The current bytes must agree through both of the original lookahead bytes.
 * A hit cannot straddle the scan limit or the resolved guest mapping. */
static int t32_index_find(const B04T32Index *idx, const uint8_t *p,
                          size_t available, size_t limit, uint32_t *offset)
{
    if (!idx->count || available < T32_KEY || limit <= T32_MIN_SKIP || p[0] != '{') return 0;
    uint32_t lo = 0, hi = idx->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (memcmp(idx->rows[mid].bytes, p, T32_KEY) < 0) lo = mid + 1;
        else hi = mid;
    }
    /* Collision runs are bounded. Misses always take the reference path. */
    for (uint32_t tried = 0; lo < idx->count && tried < 8; ++lo, ++tried) {
        const B04T32Record *r = &idx->rows[lo];
        if (memcmp(r->bytes, p, T32_KEY)) break;
        if (r->offset < limit && r->length <= available &&
            !memcmp(r->bytes, p, r->length)) {
            *offset = r->offset;
            return 1;
        }
    }
    return 0;
}

#endif
