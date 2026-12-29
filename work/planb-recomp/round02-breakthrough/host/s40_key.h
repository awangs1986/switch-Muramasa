#ifndef s40_key_h
#define s40_key_h

#include "s40_types.h"

static inline S40Span s40_key(const uint8_t *src, uint32_t n, uint32_t quote)
{
    S40Span out = { 0u, 0u, 0u, 0u, 0u, 0u };
    uint32_t i;
    uint32_t scan_quote;
    uint32_t out_quote;
    uint32_t toggles = 0u;
    uint32_t calls = 0u;
    uint32_t last = 0u;
    uint8_t pending = 0u;

    if (src == 0 || quote > 1u) {
        return out;
    }
    if ((uintptr_t)src > UINTPTR_MAX - (uintptr_t)n) {
        return out;
    }

    scan_quote = quote;
    out_quote = quote;

    for (i = 0u; i < n; ++i) {
        uint8_t c = src[i];

        if (c == 0u || c == 0x0Au || c == 0x0Du) {
            break;
        }
        if (c == 0x2Fu && scan_quote == 0u) {
            break;
        }

        if (i != 0u) {
            if (pending == 0x22u) {
                out_quote ^= 1u;
                ++toggles;
            }
            if (out_quote == 0u) {
                ++calls;
            }
            last = (uint32_t)pending;
        }

        pending = c;
        if (c == 0x22u) {
            scan_quote ^= 1u;
        }
    }

    if (i < 4u) {
        return out;
    }

    out.advance = i - 1u;
    out.quote = out_quote;
    out.toggles = toggles;
    out.calls = calls;
    out.last = last;
    out.index = 0u;
    return out;
}

#endif
