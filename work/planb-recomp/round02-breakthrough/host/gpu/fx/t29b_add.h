#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* T29-B isolated 419210 helper ABI.  The shader and this pure C reference
 * implement byte-wise unsigned saturated addition (including alpha), with no
 * weighting or rounding:
 *     out[byte] = min(255, before[byte] + source[byte]).
 * The only accepted source forms are the three unmasked loops already
 * implemented by t14_add_native.inc: solid alternating pair, linear span and
 * page-sampled (phase/step) span.  All bounds/alignment/alias checks are made
 * here or in the host glue before a command can reach the GPU. */
enum {
    T29B_CMD_SOLID = 1u,
    T29B_CMD_PAGE = 2u,
    T29B_CMD_LINEAR = 3u,
    T29B_MAX_WORDS = 1024u,
    T29B_MAX_BYTES = T29B_MAX_WORDS * 4u
};

enum {
    T29B_OK = 0,
    T29B_UNAVAILABLE = 1,
    T29B_REJECTED = 2,
    T29B_GPU_ERROR = 3
};

typedef struct {
    uint32_t mode;       /* T29B_CMD_* */
    uint32_t words;      /* destination/source span in 32-bit BGRA words */
    uint32_t phase;      /* 16.16 source coordinate relative to src[0] */
    uint32_t step;       /* signed 16.16 source delta, two's complement */
    uint32_t color0;     /* solid word for even word index */
    uint32_t color1;     /* solid word for odd word index */
    uint32_t reserved0;
    uint32_t reserved1;
} T29bCmd;

static inline bool t29b_ranges_overlap(uintptr_t a, uint32_t an,
                                       uintptr_t b, uint32_t bn) {
    if (!an || !bn) return false;
    return a <= b ? (b - a) < an : (a - b) < bn;
}

/* Validate a single command against a frozen source span.  For PAGE mode
 * src[0] is the adjusted base used by t14_add_span (the original pointer minus
 * the minimum endpoint page), and phase is already relative to that base.
 * Return false for any unproven shape, signed endpoint wrap, out-of-range
 * source word, unaligned destination or source/destination alias. */
static inline bool t29b_cmd_valid(const T29bCmd *c, uint32_t src_words,
                                  const void *src, const void *dst) {
    if (!c || !dst || ((uintptr_t)dst & 3u) || !c->words ||
        c->words > T29B_MAX_WORDS) return false;
    uint32_t dst_bytes = c->words * 4u;
    if (c->mode == T29B_CMD_SOLID) return true;
    if (!src || !src_words) return false;
    uint32_t src_bytes;
    if (c->mode == T29B_CMD_LINEAR) {
        if (src_words < c->words) return false;
        src_bytes = c->words * 4u;
    } else if (c->mode == T29B_CMD_PAGE) {
        int64_t delta = c->step <= INT32_MAX ? (int64_t)c->step :
                        (int64_t)c->step - 4294967296LL;
        int64_t end = (int64_t)c->phase + delta * (int64_t)(c->words - 1u);
        if (end < 0 || end > 4294967295LL) return false;
        uint32_t first = (uint32_t)c->phase >> 16;
        uint32_t last = (uint32_t)end >> 16;
        uint32_t hi = first > last ? first : last;
        if (hi >= src_words || hi >= T29B_MAX_WORDS) return false;
        src_bytes = (hi + 1u) * 4u;
    } else return false;
    if (t29b_ranges_overlap((uintptr_t)src, src_bytes,
                            (uintptr_t)dst, dst_bytes)) return false;
    return true;
}

/* Pure CPU differential/reference path.  before, src and after are host
 * arrays of at least c->words (and src needs the validated span).  This
 * intentionally follows the scalar t14_add_span byte loop, including
 * unsigned 16.16 phase wrap within the validated range. */
static inline void t29b_ref_add(const T29bCmd *c, const uint32_t *src,
                                const uint32_t *before, uint32_t *after) {
    for (uint32_t i = 0; i < c->words; ++i) {
        uint32_t s;
        if (c->mode == T29B_CMD_SOLID) {
            s = (i & 1u) ? c->color1 : c->color0;
        } else if (c->mode == T29B_CMD_LINEAR) {
            s = src[i];
        } else {
            uint32_t q = c->phase + i * c->step;
            s = src[q >> 16];
        }
        uint32_t d = before[i], out = 0;
        for (unsigned lane = 0; lane < 4u; ++lane) {
            uint32_t sum = ((d >> (lane * 8u)) & 255u) +
                           ((s >> (lane * 8u)) & 255u);
            if (sum > 255u) sum = 255u;
            out |= sum << (lane * 8u);
        }
        after[i] = out;
    }
}

#if defined(__SWITCH__) && defined(B04_GPU)
int b04_t29b_gpu_submit(const T29bCmd *cmd, const uint32_t *src,
                        const uint32_t *before, uint32_t *after);
void b04_t29b_gpu_shutdown(void);
bool b04_t29b_gpu_quarantined(void);
#endif
