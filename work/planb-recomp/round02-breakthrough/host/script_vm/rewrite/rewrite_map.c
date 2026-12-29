/*
 * rewrite_map.c - standalone C11 pre-rewrite + position map for T42.1.
 *
 * The scan loop, identifier boundary rule, CP936/Shift-JIS pair skip and the
 * replacement table deliberately mirror b04_horizontal_rewrite_script() in
 * the repository root.  Keep the two in lockstep: test_rewrite_map.c compares
 * every fixture byte-for-byte against the runtime implementation, and
 * REWRITE_RULE_VERSION / B04_HORIZONTAL_CACHE_ABI must both be incremented
 * when a rule changes.
 */
#include "rewrite_map.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* SHA-256 (FIPS 180-4), self-contained so the module needs no crypto  */
/* library on Win64 or aarch64-none-elf.                              */
/* ------------------------------------------------------------------ */

static uint32_t rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32u - n));
}

static void sha256_block(uint32_t state[8], const uint8_t block[64])
{
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    uint32_t i;

    for (i = 0u; i < 16u; ++i) {
        uint32_t j = i * 4u;
        w[i] = ((uint32_t)block[j] << 24) |
               ((uint32_t)block[j + 1u] << 16) |
               ((uint32_t)block[j + 2u] << 8) |
               (uint32_t)block[j + 3u];
    }
    for (i = 16u; i < 64u; ++i) {
        uint32_t s0 = rotr32(w[i - 15u], 7u) ^ rotr32(w[i - 15u], 18u) ^
                      (w[i - 15u] >> 3);
        uint32_t s1 = rotr32(w[i - 2u], 17u) ^ rotr32(w[i - 2u], 19u) ^
                      (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    a = state[0];
    b = state[1];
    c = state[2];
    d = state[3];
    e = state[4];
    f = state[5];
    g = state[6];
    h = state[7];

    for (i = 0u; i < 64u; ++i) {
        uint32_t s1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + k[i] + w[i];
        uint32_t s0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

void rewrite_map_sha256(const uint8_t *data, size_t size, uint8_t out[REWRITE_SHA256_BYTES])
{
    static const uint32_t initial[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    uint32_t state[8];
    uint64_t bits;
    uint8_t tail[64];
    size_t rem, i;

    if (out == NULL) return;
    if (data == NULL) size = 0u;

    memcpy(state, initial, sizeof(state));
    bits = (uint64_t)size * 8u;

    while (size >= 64u) {
        sha256_block(state, data);
        data += 64u;
        size -= 64u;
    }

    rem = size;
    if (rem != 0u) memcpy(tail, data, rem);
    tail[rem++] = 0x80u;
    if (rem > 56u) {
        memset(tail + rem, 0, 64u - rem);
        sha256_block(state, tail);
        rem = 0u;
    }
    memset(tail + rem, 0, 56u - rem);
    for (i = 0u; i < 8u; ++i) {
        tail[56u + i] = (uint8_t)(bits >> (56u - 8u * (unsigned)i));
    }
    sha256_block(state, tail);

    for (i = 0u; i < 8u; ++i) {
        out[i * 4u] = (uint8_t)(state[i] >> 24);
        out[i * 4u + 1u] = (uint8_t)(state[i] >> 16);
        out[i * 4u + 2u] = (uint8_t)(state[i] >> 8);
        out[i * 4u + 3u] = (uint8_t)state[i];
    }
}

/* ------------------------------------------------------------------ */
/* Rule table (same order and contents as b04_h_map[] in b04_horizontal.c) */
/* ------------------------------------------------------------------ */

typedef struct RewriteRule {
    const char *from;
    const char *to;
    uint32_t from_len;
    uint32_t to_len;
} RewriteRule;

#define REWRITE_TOKEN_RULE(f, t) \
    { (f), (t), (uint32_t)(sizeof(f) - 1u), (uint32_t)(sizeof(t) - 1u) }

static const RewriteRule k_token_rules[] = {
    /* boxed typing macros: centre/right/left x intro/out/instant */
    REWRITE_TOKEN_RULE("TypeBeginCI",       "TypeBeginHI"),
    REWRITE_TOKEN_RULE("TypeBeginCO",       "TypeBeginHO"),
    REWRITE_TOKEN_RULE("TypeBeginCIO",      "TypeBeginHIO"),
    REWRITE_TOKEN_RULE("TypeBeginCIFO",     "TypeBeginHIFO"),
    REWRITE_TOKEN_RULE("TypeBeginRI",       "TypeBeginHI"),
    REWRITE_TOKEN_RULE("TypeBeginRO",       "TypeBeginHO"),
    REWRITE_TOKEN_RULE("TypeBeginRIO",      "TypeBeginHIO"),
    REWRITE_TOKEN_RULE("TypeBeginRIFO",     "TypeBeginHIFO"),
    REWRITE_TOKEN_RULE("TypeBeginLI",       "TypeBeginHI"),
    REWRITE_TOKEN_RULE("TypeBeginLO",       "TypeBeginHO"),
    REWRITE_TOKEN_RULE("TypeBeginLIO",      "TypeBeginHIO"),
    REWRITE_TOKEN_RULE("TypeBeginLIFO",     "TypeBeginHIFO"),
    REWRITE_TOKEN_RULE("TypeBeginTimeCI",   "TypeBeginTimeHI"),
    REWRITE_TOKEN_RULE("TypeBeginTimeCO",   "TypeBeginTimeHO"),
    REWRITE_TOKEN_RULE("TypeBeginTimeCIO",  "TypeBeginTimeHIO"),
    REWRITE_TOKEN_RULE("TypeBeginTimeCIFO", "TypeBeginTimeHIFO"),
    REWRITE_TOKEN_RULE("TypeBeginTimeRI",   "TypeBeginTimeHI"),
    REWRITE_TOKEN_RULE("TypeBeginTimeRO",   "TypeBeginTimeHO"),
    REWRITE_TOKEN_RULE("TypeBeginTimeRIO",  "TypeBeginTimeHIO"),
    REWRITE_TOKEN_RULE("TypeBeginTimeRIFO", "TypeBeginTimeHIFO"),
    REWRITE_TOKEN_RULE("TypeBeginTimeLI",   "TypeBeginTimeHI"),
    REWRITE_TOKEN_RULE("TypeBeginTimeLO",   "TypeBeginTimeHO"),
    REWRITE_TOKEN_RULE("TypeBeginTimeLIO",  "TypeBeginTimeHIO"),
    REWRITE_TOKEN_RULE("TypeBeginTimeLIFO", "TypeBeginTimeHIFO"),
    /* the text object itself: font, LoadText box and Move */
    REWRITE_TOKEN_RULE("SetTextEXC",        "SetTextEXH"),
    REWRITE_TOKEN_RULE("SetTextEXR",        "SetTextEXH"),
    REWRITE_TOKEN_RULE("SetTextEXL",        "SetTextEXH"),
    REWRITE_TOKEN_RULE("SetTextEXCH",       "SetTextEXH"),
    REWRITE_TOKEN_RULE("SetTextEXhyperR",   "SetTextEXH"),
    REWRITE_TOKEN_RULE("SetTextA",          "SetTextAH"),
    REWRITE_TOKEN_RULE("TypeBeginNOHIO",    "TypeBeginHIO"),
    REWRITE_TOKEN_RULE("TypeBeginEXIO",     "TypeBeginHIO"),
    /* face-window (Fw) and no-window (Nw) helpers */
    REWRITE_TOKEN_RULE("SetFwC",            "SetFwH"),
    REWRITE_TOKEN_RULE("SetFwL",            "SetFwH"),
    REWRITE_TOKEN_RULE("SetFwR",            "SetFwH"),
    REWRITE_TOKEN_RULE("SetNwC",            "SetNwH"),
    REWRITE_TOKEN_RULE("SetNwL",            "SetNwH"),
    REWRITE_TOKEN_RULE("SetNwR",            "SetNwH"),
    REWRITE_TOKEN_RULE("FwC",               "FwH"),
    REWRITE_TOKEN_RULE("FwL",               "FwH"),
    REWRITE_TOKEN_RULE("FwR",               "FwH"),
    REWRITE_TOKEN_RULE("NwC",               "NwH"),
    REWRITE_TOKEN_RULE("NwL",               "NwH"),
    REWRITE_TOKEN_RULE("NwR",               "NwH")
};

#define REWRITE_TOKEN_RULE_COUNT \
    ((uint32_t)(sizeof(k_token_rules) / sizeof(k_token_rules[0])))

_Static_assert(sizeof(k_token_rules) / sizeof(k_token_rules[0]) == 44u,
               "rewrite token table must match b04_h_map and rule ids");

static const char k_red_from[] = "SetTextEXCColor(\"RED\");";
static const char k_dark_from[] = "SetTextEXCColor(\"#990000\");";
static const char k_to_h[] = "SetTextEXH();";

/* ------------------------------------------------------------------ */
/* Path predicate and small helpers                                    */
/* ------------------------------------------------------------------ */

static int ident_byte(unsigned char c)
{
    return c == '_' || (c >= '0' && c <= '9') ||
           (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int lower_ascii(int c)
{
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

int rewrite_map_is_story_script(const char *guest_path)
{
    const char *base = guest_path;
    const char *p;
    size_t n;

    if (guest_path == NULL) return 0;
    for (p = guest_path; *p != '\0'; ++p) {
        if (*p == '/' || *p == (char)0x5C) base = p + 1;
    }
    n = strlen(base);
    if (n < 5u) return 0;
    if (lower_ascii((unsigned char)base[0]) != 'm') return 0;
    if (!(lower_ascii((unsigned char)base[n - 4u]) == '.' &&
          lower_ascii((unsigned char)base[n - 3u]) == 'n' &&
          lower_ascii((unsigned char)base[n - 2u]) == 's' &&
          lower_ascii((unsigned char)base[n - 1u]) == 's')) {
        return 0;
    }
    return 1;
}

const char *rewrite_map_status_name(RewriteStatus status)
{
    switch (status) {
    case REWRITE_OK: return "OK";
    case REWRITE_ERR_ARGUMENT: return "ARGUMENT";
    case REWRITE_ERR_NOMEM: return "NOMEM";
    case REWRITE_ERR_ALREADY_REWRITTEN: return "ALREADY_REWRITTEN";
    case REWRITE_ERR_SOURCE_MISMATCH: return "SOURCE_MISMATCH";
    case REWRITE_ERR_DIRECTION_MISMATCH: return "DIRECTION_MISMATCH";
    case REWRITE_ERR_RULE_VERSION: return "RULE_VERSION";
    case REWRITE_ERR_RULE_MISMATCH: return "RULE_MISMATCH";
    case REWRITE_ERR_DIRECTION_INVALID: return "DIRECTION_INVALID";
    case REWRITE_ERR_OFFSET: return "OFFSET";
    case REWRITE_ERR_INTERNAL: return "INTERNAL";
    default: return "UNKNOWN";
    }
}

/* ------------------------------------------------------------------ */
/* Builder                                                             */
/* ------------------------------------------------------------------ */

typedef struct RewriteBuilder {
    uint8_t *out;
    uint32_t out_cap;
    uint32_t out_len;
    RewriteSpan *spans;
    uint32_t span_count;
    uint32_t span_cap;
} RewriteBuilder;

static RewriteStatus builder_append_span(RewriteBuilder *b,
                                         uint32_t orig_offset, uint32_t orig_len,
                                         uint32_t conv_offset, uint32_t conv_len,
                                         uint32_t kind, uint32_t rule_id)
{
    RewriteSpan *s;
    RewriteSpan *grown;
    uint32_t new_cap;
    size_t bytes;

    if (orig_len == 0u || conv_len == 0u) return REWRITE_ERR_INTERNAL;
    if (b->span_count != 0u) {
        RewriteSpan *last = &b->spans[b->span_count - 1u];
        if (kind == REWRITE_SPAN_COPY && last->kind == REWRITE_SPAN_COPY &&
            (uint64_t)last->orig_offset + (uint64_t)last->orig_len ==
                (uint64_t)orig_offset &&
            (uint64_t)last->conv_offset + (uint64_t)last->conv_len ==
                (uint64_t)conv_offset) {
            last->orig_len += orig_len;
            last->conv_len += conv_len;
            return REWRITE_OK;
        }
    }
    if (b->span_count == b->span_cap) {
        new_cap = (b->span_cap == 0u) ? 16u : b->span_cap * 2u;
        if (new_cap <= b->span_cap) return REWRITE_ERR_NOMEM;
        bytes = (size_t)new_cap * sizeof(RewriteSpan);
        if (bytes / sizeof(RewriteSpan) != (size_t)new_cap) {
            return REWRITE_ERR_NOMEM;
        }
        grown = (RewriteSpan *)realloc(b->spans, bytes);
        if (grown == NULL) return REWRITE_ERR_NOMEM;
        b->spans = grown;
        b->span_cap = new_cap;
    }
    s = &b->spans[b->span_count++];
    s->orig_offset = orig_offset;
    s->orig_len = orig_len;
    s->conv_offset = conv_offset;
    s->conv_len = conv_len;
    s->kind = kind;
    s->rule_id = rule_id;
    return REWRITE_OK;
}

static RewriteStatus scan_rewrite(const uint8_t *in, uint32_t in_size,
                                  RewriteBuilder *b, uint32_t *changes_out)
{
    const uint32_t red_len = (uint32_t)(sizeof(k_red_from) - 1u);
    const uint32_t dark_len = (uint32_t)(sizeof(k_dark_from) - 1u);
    const uint32_t to_h_len = (uint32_t)(sizeof(k_to_h) - 1u);
    uint32_t src = 0u;
    uint32_t changes = 0u;
    RewriteStatus st;

    while (src < in_size) {
        unsigned char c = in[src];
        uint32_t conv = b->out_len;

        /* Same opaque pair rule as b04_horizontal.c: lead >= 0x81 and trail
         * >= 0x40 are copied together so ASCII identifiers inside a CP936 /
         * Shift-JIS double-byte character can never be matched. */
        if (c >= 0x81u && src + 1u < in_size && in[src + 1u] >= 0x40u) {
            if (b->out_cap - b->out_len < 2u) return REWRITE_ERR_INTERNAL;
            b->out[b->out_len++] = in[src];
            b->out[b->out_len++] = in[src + 1u];
            st = builder_append_span(b, src, 2u, conv, 2u,
                                     REWRITE_SPAN_COPY, REWRITE_RULE_NONE);
            if (st != REWRITE_OK) return st;
            src += 2u;
            continue;
        }

        if (src == 0u || !ident_byte(in[src - 1u])) {
            if (in_size - src >= red_len &&
                memcmp(in + src, k_red_from, red_len) == 0) {
                if (b->out_cap - b->out_len < to_h_len) {
                    return REWRITE_ERR_INTERNAL;
                }
                memcpy(b->out + b->out_len, k_to_h, to_h_len);
                b->out_len += to_h_len;
                st = builder_append_span(b, src, red_len, conv, to_h_len,
                                         REWRITE_SPAN_STATEMENT,
                                         REWRITE_RULE_STATEMENT_RED);
                if (st != REWRITE_OK) return st;
                src += red_len;
                ++changes;
                continue;
            }
            if (in_size - src >= dark_len &&
                memcmp(in + src, k_dark_from, dark_len) == 0) {
                if (b->out_cap - b->out_len < to_h_len) {
                    return REWRITE_ERR_INTERNAL;
                }
                memcpy(b->out + b->out_len, k_to_h, to_h_len);
                b->out_len += to_h_len;
                st = builder_append_span(b, src, dark_len, conv, to_h_len,
                                         REWRITE_SPAN_STATEMENT,
                                         REWRITE_RULE_STATEMENT_DARK);
                if (st != REWRITE_OK) return st;
                src += dark_len;
                ++changes;
                continue;
            }
            {
                uint32_t i;
                int matched = 0;
                for (i = 0u; i < REWRITE_TOKEN_RULE_COUNT; ++i) {
                    const RewriteRule *r = &k_token_rules[i];
                    uint32_t n = r->from_len;
                    uint32_t m = r->to_len;
                    if (in_size - src <= n) continue;
                    if (memcmp(in + src, r->from, n) != 0) continue;
                    if (in[src + n] != '(') continue;
                    if (b->out_cap - b->out_len < m + 1u) {
                        return REWRITE_ERR_INTERNAL;
                    }
                    memcpy(b->out + b->out_len, r->to, m);
                    b->out[b->out_len + m] = '(';
                    b->out_len += m + 1u;
                    st = builder_append_span(b, src, n, conv, m,
                                             REWRITE_SPAN_TOKEN, i);
                    if (st != REWRITE_OK) return st;
                    st = builder_append_span(b, src + n, 1u, conv + m, 1u,
                                             REWRITE_SPAN_COPY,
                                             REWRITE_RULE_NONE);
                    if (st != REWRITE_OK) return st;
                    src += n + 1u;
                    ++changes;
                    matched = 1;
                    break;
                }
                if (matched) continue;
            }
        }

        if (b->out_len >= b->out_cap) return REWRITE_ERR_INTERNAL;
        b->out[b->out_len++] = c;
        st = builder_append_span(b, src, 1u, conv, 1u,
                                 REWRITE_SPAN_COPY, REWRITE_RULE_NONE);
        if (st != REWRITE_OK) return st;
        ++src;
    }

    *changes_out = changes;
    return REWRITE_OK;
}

/* ------------------------------------------------------------------ */
/* Public rewrite entry points                                         */
/* ------------------------------------------------------------------ */

RewriteStatus rewrite_map_rewrite(const RewriteRequest *request, RewriteResult *out)
{
    uint8_t hash[REWRITE_SHA256_BYTES];
    RewriteBuilder b;
    RewriteStatus st = REWRITE_OK;
    uint64_t cap64;
    uint32_t out_cap;
    uint32_t changes = 0u;
    int do_rewrite;

    if (out == NULL) return REWRITE_ERR_ARGUMENT;
    memset(out, 0, sizeof(*out));
    if (request == NULL) return REWRITE_ERR_ARGUMENT;
    if (request->source_size != 0u && request->source == NULL) {
        return REWRITE_ERR_ARGUMENT;
    }
    if (request->direction_flag != REWRITE_DIRECTION_VERTICAL &&
        request->direction_flag != REWRITE_DIRECTION_HORIZONTAL) {
        return REWRITE_ERR_DIRECTION_INVALID;
    }
    if (request->rewrite_rule_version != REWRITE_RULE_VERSION) {
        return REWRITE_ERR_RULE_VERSION;
    }
    if (request->input_rewritten_flag > 1u) return REWRITE_ERR_ARGUMENT;
    if (request->input_rewritten_flag == 1u) {
        return REWRITE_ERR_ALREADY_REWRITTEN;
    }

    rewrite_map_sha256(request->source, request->source_size, hash);
    if (request->expected_source_sha256 != NULL &&
        memcmp(hash, request->expected_source_sha256,
               REWRITE_SHA256_BYTES) != 0) {
        return REWRITE_ERR_SOURCE_MISMATCH;
    }

    cap64 = (uint64_t)request->source_size +
            (uint64_t)request->source_size / 4u + 64u;
    if (cap64 > (uint64_t)UINT32_MAX) return REWRITE_ERR_ARGUMENT;
    if (cap64 > (uint64_t)((size_t)-1)) return REWRITE_ERR_NOMEM;
    out_cap = (uint32_t)cap64;

    memset(&b, 0, sizeof(b));
    b.out = (uint8_t *)malloc((size_t)out_cap);
    if (b.out == NULL) return REWRITE_ERR_NOMEM;
    b.out_cap = out_cap;

    do_rewrite = request->direction_flag == REWRITE_DIRECTION_HORIZONTAL &&
                 rewrite_map_is_story_script(request->guest_path);
    if (do_rewrite && request->source_size != 0u) {
        st = scan_rewrite(request->source, request->source_size, &b, &changes);
    } else {
        if (request->source_size != 0u) {
            if (b.out_cap - b.out_len < request->source_size) {
                st = REWRITE_ERR_INTERNAL;
            } else {
                memcpy(b.out, request->source, request->source_size);
                b.out_len = request->source_size;
                st = builder_append_span(&b, 0u, request->source_size,
                                         0u, request->source_size,
                                         REWRITE_SPAN_COPY, REWRITE_RULE_NONE);
            }
        }
    }
    if (st != REWRITE_OK || b.out_len >= b.out_cap) {
        free(b.out);
        free(b.spans);
        return st == REWRITE_OK ? REWRITE_ERR_INTERNAL : st;
    }
    b.out[b.out_len] = 0u;

    out->bytes = b.out;
    out->byte_count = b.out_len;
    out->original_size = request->source_size;
    out->changes = changes;
    out->identity.direction_flag = request->direction_flag;
    out->identity.rewrite_rule_version = request->rewrite_rule_version;
    out->identity.rewritten_flag = (changes != 0u) ? 1u : 0u;
    memcpy(out->identity.source_sha256, hash, REWRITE_SHA256_BYTES);
    out->spans = b.spans;
    out->span_count = b.span_count;
    out->span_capacity = b.span_cap;
    return REWRITE_OK;
}

void rewrite_map_free(RewriteResult *result)
{
    if (result == NULL) return;
    free(result->bytes);
    free(result->spans);
    memset(result, 0, sizeof(*result));
}

RewriteStatus rewrite_map_validate(const RewriteIdentity *cached,
                                   const uint8_t *source, uint32_t source_size,
                                   uint32_t direction_flag,
                                   uint32_t rewrite_rule_version)
{
    uint8_t hash[REWRITE_SHA256_BYTES];

    if (cached == NULL) return REWRITE_ERR_ARGUMENT;
    if (source == NULL && source_size != 0u) return REWRITE_ERR_ARGUMENT;
    if (direction_flag != REWRITE_DIRECTION_VERTICAL &&
        direction_flag != REWRITE_DIRECTION_HORIZONTAL) {
        return REWRITE_ERR_DIRECTION_INVALID;
    }
    if (rewrite_rule_version != REWRITE_RULE_VERSION) {
        return REWRITE_ERR_RULE_VERSION;
    }
    if (cached->rewritten_flag > 1u) return REWRITE_ERR_ARGUMENT;
    if (cached->rewrite_rule_version != rewrite_rule_version) {
        return REWRITE_ERR_RULE_MISMATCH;
    }
    if (cached->direction_flag != direction_flag) {
        return REWRITE_ERR_DIRECTION_MISMATCH;
    }
    rewrite_map_sha256(source, source_size, hash);
    if (memcmp(hash, cached->source_sha256, REWRITE_SHA256_BYTES) != 0) {
        return REWRITE_ERR_SOURCE_MISMATCH;
    }
    return REWRITE_OK;
}

/* ------------------------------------------------------------------ */
/* Mapping lookups                                                     */
/* ------------------------------------------------------------------ */

static const RewriteSpan *find_span(const RewriteSpan *spans, uint32_t count,
                                    uint32_t offset, int by_orig)
{
    uint32_t lo = 0u;
    uint32_t hi = count;

    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        const RewriteSpan *s = &spans[mid];
        uint32_t start = by_orig ? s->orig_offset : s->conv_offset;
        uint32_t len = by_orig ? s->orig_len : s->conv_len;
        if (offset < start) {
            hi = mid;
        } else if ((uint64_t)offset >= (uint64_t)start + (uint64_t)len) {
            lo = mid + 1u;
        } else {
            return s;
        }
    }
    return NULL;
}

RewriteStatus rewrite_map_orig_to_conv(const RewriteResult *result,
                                       uint32_t orig_offset,
                                       uint32_t *conv_offset)
{
    const RewriteSpan *s;

    if (result == NULL || conv_offset == NULL) return REWRITE_ERR_ARGUMENT;
    if (orig_offset > result->original_size) return REWRITE_ERR_OFFSET;
    if (orig_offset == result->original_size) {
        *conv_offset = result->byte_count;
        return REWRITE_OK;
    }
    s = find_span(result->spans, result->span_count, orig_offset, 1);
    if (s == NULL) return REWRITE_ERR_OFFSET;
    if (s->kind == REWRITE_SPAN_COPY) {
        *conv_offset = s->conv_offset + (orig_offset - s->orig_offset);
    } else {
        *conv_offset = s->conv_offset;
    }
    return REWRITE_OK;
}

RewriteStatus rewrite_map_conv_to_orig(const RewriteResult *result,
                                       uint32_t conv_offset,
                                       uint32_t *orig_offset)
{
    const RewriteSpan *s;

    if (result == NULL || orig_offset == NULL) return REWRITE_ERR_ARGUMENT;
    if (conv_offset > result->byte_count) return REWRITE_ERR_OFFSET;
    if (conv_offset == result->byte_count) {
        *orig_offset = result->original_size;
        return REWRITE_OK;
    }
    s = find_span(result->spans, result->span_count, conv_offset, 0);
    if (s == NULL) return REWRITE_ERR_OFFSET;
    if (s->kind == REWRITE_SPAN_COPY) {
        *orig_offset = s->orig_offset + (conv_offset - s->conv_offset);
    } else {
        *orig_offset = s->orig_offset;
    }
    return REWRITE_OK;
}

const RewriteSpan *rewrite_map_span_at_orig(const RewriteResult *result,
                                            uint32_t orig_offset)
{
    if (result == NULL || orig_offset >= result->original_size) return NULL;
    return find_span(result->spans, result->span_count, orig_offset, 1);
}

const RewriteSpan *rewrite_map_span_at_conv(const RewriteResult *result,
                                            uint32_t conv_offset)
{
    if (result == NULL || conv_offset >= result->byte_count) return NULL;
    return find_span(result->spans, result->span_count, conv_offset, 0);
}
