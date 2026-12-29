#ifndef S40_APPLY_H
#define S40_APPLY_H

#include "s40_types.h"

static inline S40Span s40_apply(const uint8_t *src, uint32_t n, uint32_t va,
                                uint32_t bound, uint32_t quote,
                                const uint8_t *keys, uint32_t key_bytes)
{
    S40Span zero = {0u, 0u, 0u, 0u, 0u, 0u};

    if (!src || !keys || key_bytes != 2048u || quote > 1u ||
        va == 0u || bound <= va || n == 0u || n > UINT32_MAX - va) {
        return zero;
    }

    uintptr_t sb = (uintptr_t)src;
    uintptr_t kb = (uintptr_t)keys;
    if ((uintptr_t)n > UINTPTR_MAX - sb ||
        (uintptr_t)2048u > UINTPTR_MAX - kb) {
        return zero;
    }
    uintptr_t se = sb + (uintptr_t)n;
    uintptr_t ke = kb + (uintptr_t)2048u;
    if (sb < ke && kb < se) {
        return zero;
    }

    uint32_t limit = n;
    uint32_t bspan = bound - va;
    if (bspan < limit) {
        limit = bspan;
    }

    uint32_t idx = 512u;
    for (uint32_t ki = 0u; ki < 512u; ++ki) {
        uint32_t o = ki << 2;
        uint32_t k = (uint32_t)keys[o]
                   | ((uint32_t)keys[o + 1u] << 8)
                   | ((uint32_t)keys[o + 2u] << 16)
                   | ((uint32_t)keys[o + 3u] << 24);
        if (k == 0u) {
            idx = ki;
            break;
        }
        if (k >= va) {
            uint32_t d = k - va;
            if (d < limit) {
                limit = d;
            }
        }
    }
    if (limit == 0u) {
        return zero;
    }

    uint32_t q = quote;
    uint32_t toggles = 0u;
    uint32_t calls = 0u;
    uint32_t pos = 0u;
    while (pos < limit) {
        uint8_t c = src[pos];
        if (c == 0u || c == 0x3Cu ||
            (q == 0u && (c == 0x2Fu || c == 0x0Du || c == 0x0Au))) {
            break;
        }
        if (c == 0x22u) {
            q ^= 1u;
            ++toggles;
        }
        if (q == 0u) {
            ++calls;
        }
        ++pos;
    }

    if (pos < 4u) {
        return zero;
    }

    uint8_t tail = src[pos - 1u];
    uint32_t out_quote = q;
    uint32_t out_toggles = toggles;
    uint32_t out_calls = calls;
    if (tail == 0x22u) {
        out_quote ^= 1u;
        --out_toggles;
    }
    if (q == 0u) {
        --out_calls;
    }

    S40Span out;
    out.advance = pos - 1u;
    out.quote = out_quote;
    out.toggles = out_toggles;
    out.calls = out_calls;
    out.last = (uint32_t)src[pos - 2u];
    out.index = idx;
    return out;
}

#endif
