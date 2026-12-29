// Pure CPU T29-B reference/differential test. No GPU, game data or network.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <algorithm>

#include "t29b_add.h"
enum { T14_SOLID, T14_PAGE, T14_LINEAR };
#include "../../t14_add_native.inc"

static uint32_t rng_state = 0x529b2026u;
static uint32_t rnd() {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static bool fail(const char *tag, uint32_t i, uint8_t a, uint8_t b) {
    std::fprintf(stderr, "T29B_CPU_FAIL tag=%s word=%u oracle=%u ref=%u\n",
                 tag, i, unsigned(a), unsigned(b));
    return false;
}

static T29bCmd make_cmd(unsigned kind, uint32_t words, uint32_t phase,
                        uint32_t step, uint64_t fixed) {
    T29bCmd c{};
    c.words = words;
    if (kind == 0u) { // T14_SOLID
        c.mode = T29B_CMD_SOLID;
        c.color0 = uint32_t(fixed);
        c.color1 = uint32_t(fixed >> 32);
    } else if (kind == 1u) { // T14_PAGE
        c.mode = T29B_CMD_PAGE;
        c.phase = phase;
        c.step = step;
    } else {
        c.mode = T29B_CMD_LINEAR;
    }
    return c;
}

static bool compare_case(unsigned kind, uint32_t words, uint32_t phase,
                         uint32_t step, uint64_t fixed,
                         const std::vector<uint32_t> &before,
                         const std::vector<uint32_t> &src) {
    const uint32_t bytes = words * 4u;
    T29bCmd c = make_cmd(kind, words, phase, step, fixed);
    uint32_t src_words = kind == 2u ? words : (kind == 1u ? (uint32_t)src.size() : 0u);
    if (!t29b_cmd_valid(&c, src_words, kind == 0u ? nullptr : src.data(), before.data()))
        return fail("validation", 0, 0, 0);
    std::vector<uint32_t> oracle = before;
    std::vector<uint32_t> ref(words);
    const uint8_t *sp = kind == 0u ? nullptr : (const uint8_t *)src.data();
    t14_add_span((uint8_t *)oracle.data(), sp, bytes, kind, phase, step, fixed);
    t29b_ref_add(&c, src.data(), before.data(), ref.data());
    const uint8_t *a = (const uint8_t *)oracle.data();
    const uint8_t *b = (const uint8_t *)ref.data();
    if (std::memcmp(a, b, bytes) != 0) {
        uint32_t i = 0;
        while (i < bytes && a[i] == b[i]) ++i;
        return fail("cpu_ref_mismatch", i / 4u, a[i], b[i]);
    }
    return true;
}

int main() {
    uint64_t cases = 0, words_total = 0, bytes_total = 0;
    unsigned bad = 0, rejects = 0, neg_detected = 0;

    // Exhaust every destination/source byte pair in all four lanes.  This
    // includes alpha=0 and alpha=255 and makes saturation explicit.
    for (uint32_t d = 0; d < 256u; ++d) {
        for (uint32_t s = 0; s < 256u; ++s) {
            uint32_t dw = d | (d << 8) | (d << 16) | (d << 24);
            uint32_t sw = s | (s << 8) | (s << 16) | (s << 24);
            std::vector<uint32_t> before = {dw};
            std::vector<uint32_t> src = {sw};
            if (!compare_case(2u, 1u, 0, 0, 0, before, src)) { ++bad; goto done; }
            ++cases; ++words_total; bytes_total += 4u;
        }
    }

    // Fixed edge vectors: transparent pixels, 0x00/0xff, 0xfe+1, alpha-only
    // changes and odd/even solid pair alternation.
    {
        const uint32_t patterns[] = {0x00000000u, 0xffffffffu, 0x00ffffffu,
                                     0xff000000u, 0x01020304u, 0xfefdfc7fu,
                                     0x807f0100u, 0x7f80ff00u};
        for (unsigned kind = 0; kind < 3u; ++kind) {
            for (uint32_t pat = 0; pat < 8u; ++pat) {
                uint32_t n = 1u + pat * 17u;
                std::vector<uint32_t> before(n), src(n * 4u + 8u);
                for (uint32_t i = 0; i < n; ++i) {
                    before[i] = patterns[(i + pat) & 7u] ^
                                (kind == 2u ? 0u : (i & 1u ? 0x01010101u : 0u));
                    src[i] = patterns[(i + pat + 3u) & 7u];
                }
                for (uint32_t i = n; i < src.size(); ++i) src[i] = rnd();
                uint32_t phase = kind == 1u ? ((n - 1u) << 16) + 0x4321u : 0u;
                uint32_t step = kind == 1u ? 0xffff8001u : 0u;
                uint64_t fixed = 0xfefdfc7f80ff0001ull;
                if (!compare_case(kind, n, phase, step, fixed, before, src)) { ++bad; goto done; }
                ++cases; words_total += n; bytes_total += uint64_t(n) * 4u;
            }
        }
    }

    // Randomized valid cases over all three forms and boundary lengths.
    {
        const uint32_t lens[] = {1, 2, 3, 4, 7, 15, 16, 31, 32, 63, 64, 127,
                                 128, 255, 256, 511, 512, 1023, 1024};
        const uint32_t lc = sizeof(lens) / sizeof(lens[0]);
        for (unsigned round = 0; round < 2400u; ++round) {
            unsigned kind = round % 3u;
            uint32_t words = lens[(round / 3u) % lc];
            uint32_t phase = 0, step = 0;
            uint64_t fixed = (uint64_t(rnd()) << 32) | rnd();
            std::vector<uint32_t> before(words), src(words * 4u + 8u);
            for (auto &v : before) v = rnd();
            for (auto &v : src) v = rnd();
            if (kind == 1u) {
                // Keep the signed 16.16 endpoints inside the source span and
                // include negative, zero, fractional and whole-word steps.
                uint32_t span = (words > 8u ? 8u : words) * 65536u;
                step = (round % 5u == 0u) ? 0u :
                       (round % 5u == 1u) ? 0xffff0000u :
                       (round % 5u == 2u) ? 0x0000eb3eu :
                       (round % 5u == 3u) ? 0x00017fff : 0xffff8001u;
                uint32_t delta = uint32_t(int32_t(step));
                // Pick phase so both 16.16 endpoints are in [0, span].
                uint32_t low = round % 4u;
                phase = (low << 16) + (rnd() & 0xffffu);
                int64_t end = int64_t(phase) + int64_t(int32_t(delta)) * int64_t(words - 1u);
                if (end < 0 || end > int64_t(span)) {
                    // Fall back to a safe monotone range inside the buffer.
                    uint32_t step_abs = std::min<uint32_t>(65536u, span / (words > 1u ? words - 1u : 1u));
                    if (round & 1u) { step = (uint32_t)(-int32_t(step_abs)); phase = span; }
                    else { step = step_abs; phase = 0; }
                }
                src.resize(std::max<uint32_t>((uint32_t)src.size(), words + 16u));
            }
            if (!compare_case(kind, words, phase, step, fixed, before, src)) { ++bad; goto done; }
            ++cases; words_total += words; bytes_total += uint64_t(words) * 4u;
        }
    }

    // Validation negatives: every expected failure is a deliberate bypass.
    {
        T29bCmd c{};
        uint8_t buf[64] = {};
        auto deny = [&](T29bCmd q, uint32_t sw, const void *s, const void *d) {
            if (t29b_cmd_valid(&q, sw, s, d)) return false;
            ++rejects;
            return true;
        };
        c.words = 1; c.mode = T29B_CMD_LINEAR;
        if (!deny(c, 1, nullptr, buf)) { ++bad; goto done; } // null src
        if (!deny(c, 0, buf, buf)) { ++bad; goto done; } // src_words too small
        if (!deny(c, 1, buf, buf)) { ++bad; goto done; } // alias equal
        c.words = 2;
        if (!deny(c, 1, buf, buf + 32)) { ++bad; goto done; } // src_words < words
        c.words = 1;
        c.mode = T29B_CMD_PAGE; c.words = 2; c.phase = 0xffffffffu; c.step = 1;
        if (!deny(c, 2, buf, buf + 32)) { ++bad; goto done; } // phase endpoint wrap
        c.phase = 0; c.step = 0x80000000u; // huge negative step -> negative endpoint
        if (!deny(c, 2, buf, buf + 32)) { ++bad; goto done; }
        c.phase = 3u << 16; c.step = 0; c.words = 4;
        if (!deny(c, 3, buf, buf + 32)) { ++bad; goto done; } // source index out of range
        c.phase = 0; c.step = 0; c.words = 1025; c.mode = T29B_CMD_LINEAR;
        if (!deny(c, 1025, buf, buf + 32)) { ++bad; goto done; } // too many words
        c.words = 1; c.mode = 99;
        if (!deny(c, 1, buf, buf + 32)) { ++bad; goto done; } // bad mode
        c.words = 1; c.mode = T29B_CMD_LINEAR;
        if (!deny(c, 1, buf, buf + 1)) { ++bad; goto done; } // unaligned dst
        c.words = 1; c.mode = T29B_CMD_SOLID;
        if (!t29b_cmd_valid(&c, 0, nullptr, buf + 32)) { ++bad; goto done; }
    }

    // Deliberately wrong weighted reference must be caught on transparent /
    // saturation input; proves the differential harness is not vacuous.
    {
        T29bCmd c{};
        c.mode = T29B_CMD_SOLID; c.words = 4;
        c.color0 = 0xff010203u; c.color1 = 0x00fefdfcu;
        uint32_t before[4] = {0x00000000u, 0xffffffffu, 0x80ffffffu, 0x7f000000u};
        uint32_t ref[4], wrong[4];
        t29b_ref_add(&c, nullptr, before, ref);
        for (unsigned i = 0; i < 4u; ++i) {
            uint32_t s = (i & 1u) ? c.color1 : c.color0;
            wrong[i] = 0;
            for (unsigned l = 0; l < 4u; ++l) {
                uint32_t v = ((before[i] >> (8u * l)) & 255u) +
                             ((((s >> (8u * l)) & 255u) * 255u) >> 8u);
                if (v > 255u) v = 255u;
                wrong[i] |= v << (8u * l);
            }
        }
        if (std::memcmp(ref, wrong, sizeof(ref)) != 0) ++neg_detected;
        else { ++bad; goto done; }
    }

done:
    std::printf("T29B_CPU_%s cases=%llu words=%llu bytes=%llu bad=%u rejects=%u neg_detected=%u\n",
                bad ? "FAIL" : "PASS", (unsigned long long)cases,
                (unsigned long long)words_total, (unsigned long long)bytes_total,
                bad, rejects, neg_detected);
    return bad ? 1 : 0;
}
