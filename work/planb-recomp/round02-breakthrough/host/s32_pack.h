#ifndef B04_S32_PACK_H
#define B04_S32_PACK_H

/* Stage32 offline immutable pure-scan data.
 * Header-only so the Switch runtime, the Windows standalone unit test and the
 * Python compiler cross-check all use the same independent reference rules.
 * No guest pointer is ever stored here: entries only contain source bytes and
 * already-proved integer results. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define S32_SOURCE_MAGIC "MRS32SRC"
#define S32_PACK_MAGIC   "MRS32PK1"
#define S32_FORMAT_VERSION 2u
#define S32_MAX_ENTRIES 512u
#define S32_MAX_PACK (1u << 20)
#define S32_MAX_PAYLOAD 16384u
#define S32_CAPTURE_MAX_BYTES 262144u
#define S32_CAPTURE_MAX_RECORDS 1024u
#define S32_CAPTURE_MAX_RECORD 16384u
#define S32_HASH_BUCKETS 1024u
#define S32_HASH_NIL 0xFFFFu

enum {
    S32_KIND_GBAL = 1u,
    S32_KIND_BLOCK = 2u,
    S32_KIND_LINE = 3u
};
#define S32_NONE 0xFFFFFFFFu

typedef struct {
    uint32_t kind, payload_len, source_crc;
    uint32_t aux[5];
    uint8_t leadmask[32];
    const uint8_t *payload;
} S32Entry;

typedef struct {
    const uint8_t *image;
    uint32_t size;
    uint32_t count;
    S32Entry entries[S32_MAX_ENTRIES];
    /* Built once at load: kind ranges and a prefix fingerprint index so a
     * hot lookup never walks all 512 entries. */
    uint16_t kind_start[4];
    uint16_t kind_count[4];
    uint16_t kind_keylen_mask[4]; /* bits 0..7: loaded keylen 1..8 per kind */
    uint16_t hash_head[S32_HASH_BUCKETS];
    uint16_t hash_next[S32_MAX_ENTRIES];
} S32Pack;

/* Per-call stack scratch used by the runtime wrappers.  No guest pointer is
 * retained after the call that filled it returns. */
typedef struct S32GbalPending {
    uint32_t mode, entry_esp, p, exp_eax, exp_slot, bytes;
    uint32_t saved_ebx, saved_esi, saved_edi, saved_ebp, saved_ecx, saved_edx;
} S32GbalPending;
typedef struct {
    uint32_t mode, entry_esp, cur, p, advance, retv, bytes;
} S32LinePending;

static uint32_t s32_rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t s32_crc32_update(uint32_t crc, const uint8_t *data, uint32_t len)
{
    static const uint32_t tab[16] = {
        0x00000000u,0x1DB71064u,0x3B6E20C8u,0x26D930ACu,
        0x76DC4190u,0x6B6B51F4u,0x4DB26158u,0x5005713Cu,
        0xEDB88320u,0xF00F9344u,0xD6D6A3E8u,0xCB61B38Cu,
        0x9B64C2B0u,0x86D3D2D4u,0xA00AE278u,0xBDBDF21Cu
    };
    uint32_t c = ~crc;
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t b = data[i];
        c = (c >> 4) ^ tab[(c ^ b) & 0x0Fu];
        c = (c >> 4) ^ tab[(c ^ (b >> 4)) & 0x0Fu];
    }
    return ~c;
}
static uint32_t s32_crc32(const uint8_t *data, uint32_t len)
{
    return s32_crc32_update(0u, data, len);
}

static int s32_lead(const uint8_t mask[32], uint8_t c)
{
    return (mask[c >> 3] >> (c & 7u)) & 1u;
}

typedef struct {
    int ok, ret;
    uint32_t cur, advance, max_read;
} S32LineRef;

/* Mirror of 0x414730 exactly byte-for-byte.  It only advances a cursor and
 * reads; the caller performs the real cursor slot write. */
static void s32_ref_line(const uint8_t *buf, uint32_t len, uint32_t start,
                         S32LineRef *out)
{
    uint32_t cur = start, max_read = start, p;
    uint32_t c0;
    out->ok = 0; out->ret = 0; out->cur = start; out->advance = 0; out->max_read = start;
    if (start >= len) return;
#define S32_RD(ix, var) do { \
        uint32_t _i = (uint32_t)(ix); \
        if (_i >= len) return; \
        if (_i > max_read) max_read = _i; \
        (var) = buf[_i]; \
    } while (0)
    S32_RD(p = start, c0);
    if (c0 == 0u) { out->ok = 1; return; }
    {
        uint32_t c1;
        S32_RD(start + 1u, c1);
        if (c0 == 0x2Fu && c1 == 0x2Fu) {
            for (;;) {
                uint32_t q, qc;
                q = cur;
                S32_RD(q, qc);
                if (qc == 0x0Du || qc == 0x0Au) break;
                ++q; cur = q;
                S32_RD(q, qc);
                if (qc == 0u) break;
            }
            p = cur + 1u; cur = p;
        } else if (c0 == 0x2Fu && c1 == 0x2Au) {
            uint32_t depth = 1u;
            p = start + 2u; cur = p;
            {
                uint32_t at;
                S32_RD(p, at);
                if (at != 0u) {
                    for (;;) {
                        uint32_t q = cur, q0, q1, pair;
                        S32_RD(q, q0);
                        S32_RD(q + 1u, q1);
                        pair = (q0 << 8) | q1;
                        if (pair == 0x2F2Au) {
                            ++depth; q += 2u; cur = q;
                        } else if (pair == 0x2A2Fu) {
                            --depth;
                            if (depth == 0u) break;
                            q += 2u; cur = q;
                        } else {
                            cur = q + 1u;
                        }
                        S32_RD(cur, at);
                        if (at == 0u) break;
                    }
                }
            }
            p = cur + 2u; cur = p;
            {
                uint32_t at;
                S32_RD(p, at);
                if (at == 0x0Du) { ++p; cur = p; }
            }
        } else if (c0 == 0x0Du || c0 == 0x0Au) {
            uint32_t at;
            p = start + 1u; cur = p;
            S32_RD(p, at);
            if (at == 0x0Au) { ++p; cur = p; }
            S32_RD(p, at);
            if (at != '.') {
                out->ok = 1; out->ret = 1; out->cur = cur;
                out->advance = cur - start; out->max_read = max_read;
                return;
            }
            for (;;) {
                uint32_t q = cur, qc;
                S32_RD(q, qc);
                if (qc == 0x0Du || qc == 0x0Au) break;
                ++q; cur = q;
                S32_RD(q, qc);
                if (qc == 0u) break;
            }
            out->ok = 1; out->ret = 1; out->cur = cur;
            out->advance = cur - start; out->max_read = max_read;
            return;
        } else {
            out->ok = 1; out->ret = 0; out->cur = start;
            out->advance = 0; out->max_read = max_read;
            return;
        }
    }
    {
        uint32_t at;
        p = cur;
        S32_RD(p, at);
        if (at == 0x0Au) { ++p; cur = p; }
    }
    if (cur < start) return;
    out->ok = 1; out->ret = 1; out->cur = cur;
    out->advance = cur - start; out->max_read = max_read;
#undef S32_RD
}

typedef struct {
    int ok;
    uint32_t result_off;  /* S32_NONE or offset from buffer base */
    uint32_t cursor_off;
    uint32_t max_read;
} S32GbalRef;

/* Mirror of 0x414690 on a bounded immutable source window.  `start` is the
 * pointer passed to the leaf; offsets in result/cursor are from `buf`. */
static void s32_ref_gbal(const uint8_t *buf, uint32_t len, uint32_t start,
                         const uint8_t leadmask[32], uint32_t mbcs,
                         S32GbalRef *out)
{
    uint32_t cur = start, max_read = start;
    uint32_t quotes = 0u, depth = 0u;
    out->ok = 0; out->result_off = S32_NONE; out->cursor_off = start; out->max_read = start;
    if (start >= len) return;
#define S32_GRD(ix, var) do { \
        uint32_t _i = (uint32_t)(ix); \
        if (_i >= len) return; \
        if (_i > max_read) max_read = _i; \
        (var) = buf[_i]; \
    } while (0)
    {
        uint32_t c0;
        S32_GRD(start, c0);
        if (c0 == 0u) {
            out->ok = 1; out->result_off = S32_NONE; out->cursor_off = start;
            out->max_read = max_read; return;
        }
    }
    for (;;) {
        uint32_t c;
        if (quotes == 0u) {
            S32LineRef lr;
            s32_ref_line(buf, len, cur, &lr);
            if (!lr.ok) return;
            if (lr.max_read > max_read) max_read = lr.max_read;
            cur = lr.cur;
            if (lr.ret != 0) {
                uint32_t nc;
                S32_GRD(cur, nc);
                if (nc != 0u) continue;
                out->ok = 1; out->result_off = S32_NONE; out->cursor_off = cur;
                out->max_read = max_read; return;
            }
        }
        S32_GRD(cur, c);
        if (c == '}' && quotes == 0u) {
            --depth;
            if (depth == 0u) {
                out->ok = 1; out->result_off = cur; out->cursor_off = cur;
                out->max_read = max_read; return;
            }
            if ((int32_t)depth < 0) {
                out->ok = 1; out->result_off = S32_NONE; out->cursor_off = cur;
                out->max_read = max_read; return;
            }
            goto advance;
        }
        if (c == '{' && quotes == 0u) {
            ++depth;
            goto advance;
        }
        if (c == '"') {
            if (start != cur) {
                int64_t e;
                if (start > cur) return;
                e = (int64_t)cur - 1;
                if (mbcs) {
                    for (;;) {
                        uint32_t eb;
                        --e;
                        if ((int64_t)start > e) break;
                        if (e < (int64_t)start || e >= (int64_t)len) return;
                        S32_GRD((uint32_t)e, eb);
                        if (!s32_lead(leadmask, (uint8_t)eb)) break;
                    }
                    e = (int64_t)cur - (((int64_t)cur - e) & 1) - 1;
                }
                if (e < (int64_t)start || e >= (int64_t)len) return;
                {
                    uint32_t eb;
                    S32_GRD((uint32_t)e, eb);
                    if (eb == 0x5Cu) goto advance;
                }
            }
            quotes = ~quotes;
        }
    advance:
        {
            uint32_t c2, nb;
            S32_GRD(cur, c2);
            ++cur;
            if (s32_lead(leadmask, (uint8_t)c2)) {
                S32_GRD(cur, nb);
                if (nb != 0u) ++cur;
            }
        }
        {
            uint32_t nc;
            S32_GRD(cur, nc);
            if (nc != 0u) continue;
            out->ok = 1; out->result_off = S32_NONE; out->cursor_off = cur;
            out->max_read = max_read; return;
        }
    }
#undef S32_GRD
}

typedef struct {
    int ok;
    uint32_t brace_off, gbal_rel, begin_field, string_len, max_read;
} S32BlockRef;

/* Mirror of 0x474620's pure scan; the runtime still writes every context
 * field and calls the real 0x414690 at the same stack locations. */
static void s32_ref_block(const uint8_t *buf, uint32_t len, uint32_t start,
                          const uint8_t leadmask[32], uint32_t mbcs,
                          S32BlockRef *out)
{
    uint32_t str_len = 0u, i, brace = S32_NONE, max_read = start;
    out->ok = 0; out->brace_off = S32_NONE; out->gbal_rel = S32_NONE;
    out->begin_field = S32_NONE; out->string_len = 0u; out->max_read = start;
    if (start >= len) return;
    while (start + str_len < len && buf[start + str_len] != 0u) ++str_len;
    if (start + str_len >= len) return;
    max_read = start + str_len;
    out->string_len = str_len;
    for (i = 0u; i < str_len; ++i) {
        if (buf[start + i] == '{') { brace = i; break; }
    }
    if (brace == S32_NONE) { out->ok = 1; out->brace_off = S32_NONE; return; }
    out->brace_off = brace;
    {
        S32GbalRef gr;
        uint32_t result_abs;
        s32_ref_gbal(buf, len, start + brace, leadmask, mbcs, &gr);
        if (!gr.ok) return;
        if (gr.max_read > max_read) max_read = gr.max_read;
        if (gr.result_off == S32_NONE) {
            out->ok = 1; out->gbal_rel = S32_NONE; out->begin_field = S32_NONE;
            out->max_read = max_read; return;
        }
        result_abs = gr.result_off;
        if (result_abs < 6u) return;
        out->gbal_rel = result_abs - (start + brace);
        {
            uint32_t limit = result_abs - 6u;
            uint32_t s32sp = start + brace;
            while (s32sp < limit) {
                uint32_t b6, b7;
                if (s32sp + 7u >= len) return;
                if (s32sp + 7u > max_read) max_read = s32sp + 7u;
                b6 = buf[s32sp + 6u];
                b7 = buf[s32sp + 7u];
                if (buf[s32sp] == 'b' && buf[s32sp + 1u] == 'e' &&
                    buf[s32sp + 2u] == 'g' && buf[s32sp + 3u] == 'i' &&
                    buf[s32sp + 4u] == 'n' && buf[s32sp + 5u] == ':' &&
                    (b6 == 0x20u || b6 == 0x09u || b6 == 0x0Du || b6 == 0x0Au ||
                     (b6 == 0x81u && b7 == 0x40u))) {
                    out->begin_field = s32sp + 6u - start;
                    break;
                }
                ++s32sp;
            }
        }
        out->ok = 1; out->max_read = max_read;
    }
}

static void s32_entry_key(const S32Entry *e, uint8_t key[8])
{
    memset(key, 0, 8);
    memcpy(key, e->payload, e->payload_len < 8u ? e->payload_len : 8u);
}

static int s32_entry_cmp(const S32Entry *a, const S32Entry *b)
{
    uint8_t ka[8], kb[8];
    int c;
    if (a->kind != b->kind) return a->kind < b->kind ? -1 : 1;
    s32_entry_key(a, ka); s32_entry_key(b, kb);
    c = memcmp(ka, kb, 8); if (c) return c;
    if (a->payload_len != b->payload_len)
        return a->payload_len < b->payload_len ? -1 : 1;
    if (a->source_crc != b->source_crc)
        return a->source_crc < b->source_crc ? -1 : 1;
    for (unsigned i = 0; i < 5u; ++i) {
        if (a->aux[i] != b->aux[i]) return a->aux[i] < b->aux[i] ? -1 : 1;
    }
    c = memcmp(a->leadmask, b->leadmask, 32);
    return c;
}

static uint32_t s32_entry_keylen(const S32Entry *e)
{
    return e->payload_len < 8u ? e->payload_len : 8u;
}

static int s32_keylen_present(const S32Pack *pack, uint32_t kind, uint32_t kl)
{
    if (!pack || kind >= 4u || kl < 1u || kl > 8u) return 0;
    return (pack->kind_keylen_mask[kind] & (uint16_t)(1u << (kl - 1u))) != 0u;
}

static uint32_t s32_hash_bytes(uint32_t kind, const uint8_t *bytes, uint32_t kl)
{
    uint32_t h = 2166136261u ^ (kind * 0x9E3779B9u) ^ kl;
    for (uint32_t i = 0; i < kl; ++i) {
        h ^= bytes[i];
        h *= 16777619u;
    }
    return h ^ (h >> 16);
}

static uint32_t s32_hash_slot(uint32_t kind, const uint8_t *bytes, uint32_t kl)
{
    return s32_hash_bytes(kind, bytes, kl) & (S32_HASH_BUCKETS - 1u);
}

/* Parse and independently re-prove every entry against its immutable source
 * bytes.  A corrupt, unsorted, forged or stale pack is rejected as a whole. */
static int s32_pack_parse(S32Pack *pack, const uint8_t *image, uint32_t size)
{
    uint32_t count, at = 32u, gbal_n = 0, block_n = 0, line_n = 0;
    if (!pack) return 0;
    memset(pack, 0, sizeof *pack);
    for (unsigned k = 1u; k < 4u; ++k) pack->kind_start[k] = S32_HASH_NIL;
    memset(pack->hash_head, 0xFF, sizeof pack->hash_head);
    if (!image || size < 32u || size > S32_MAX_PACK) return 0;
    if (memcmp(image, S32_PACK_MAGIC, 8) != 0) return 0;
    if (s32_rd32le(image + 8) != S32_FORMAT_VERSION) return 0;
    if (s32_rd32le(image + 12) != size) return 0;
    count = s32_rd32le(image + 16);
    if (s32_rd32le(image + 20) != 0u) return 0;
    if (count == 0u || count > S32_MAX_ENTRIES) return 0;
    if (s32_rd32le(image + 28) != s32_crc32(image, 28u)) return 0;
    if (s32_rd32le(image + 24) != s32_crc32(image + 32u, size - 32u)) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        S32Entry *e = &pack->entries[i];
        if (size - at < 64u) return 0;
        e->kind = s32_rd32le(image + at);
        e->payload_len = s32_rd32le(image + at + 4u);
        e->source_crc = s32_rd32le(image + at + 8u);
        for (unsigned j = 0; j < 5u; ++j) e->aux[j] = s32_rd32le(image + at + 12u + j * 4u);
        memcpy(e->leadmask, image + at + 32u, 32u);
        at += 64u;
        if (e->payload_len == 0u || e->payload_len > S32_MAX_PAYLOAD ||
            e->payload_len > size - at) return 0;
        e->payload = image + at;
        at += e->payload_len;
        if (s32_crc32(e->payload, e->payload_len) != e->source_crc) return 0;
        if (i && s32_entry_cmp(&pack->entries[i - 1u], e) >= 0) return 0;
        if (e->kind == S32_KIND_GBAL) {
            S32GbalRef gr;
            if (e->aux[2] > 1u || e->aux[3] != 0u || e->aux[4] != 0u) return 0;
            s32_ref_gbal(e->payload, e->payload_len, 0u, e->leadmask,
                         e->aux[2], &gr);
            if (!gr.ok || gr.result_off == S32_NONE ||
                gr.cursor_off != gr.result_off) return 0;
            if (gr.max_read >= e->payload_len || gr.max_read + 1u != e->payload_len)
                return 0;
            if (gr.result_off >= e->payload_len ||
                e->payload[gr.result_off] != '}') return 0;
            /* A NUL may only be the one-byte line-scan lookahead directly
             * after the closing brace; never a premature NUL truncation. */
            for (uint32_t z = 0; z < e->payload_len; ++z) {
                if (e->payload[z] != 0u) continue;
                if (z + 1u != e->payload_len ||
                    e->payload_len != gr.result_off + 2u) return 0;
            }
            if (gr.result_off != e->aux[0] || gr.cursor_off != e->aux[1]) return 0;
            ++gbal_n;
        } else if (e->kind == S32_KIND_BLOCK) {
            S32BlockRef br;
            if (e->aux[4] > 1u) return 0;
            s32_ref_block(e->payload, e->payload_len, 0u, e->leadmask,
                          e->aux[4], &br);
            if (!br.ok || br.max_read >= e->payload_len) return 0;
            if (br.brace_off == S32_NONE) return 0;
            if (br.string_len >= e->payload_len ||
                e->payload[br.string_len] != 0u) return 0;
            if (br.brace_off != e->aux[0] || br.gbal_rel != e->aux[1] ||
                br.begin_field != e->aux[2] || br.string_len != e->aux[3] ||
                e->aux[4] != (e->aux[4] & 1u)) return 0;
            if (br.max_read + 1u != e->payload_len) return 0;
            ++block_n;
        } else if (e->kind == S32_KIND_LINE) {
            S32LineRef lr;
            if (e->aux[1] != 1u || e->aux[3] != 0u || e->aux[4] != 0u) return 0;
            for (uint32_t z = 0; z < e->payload_len; ++z)
                if (e->payload[z] == 0u) return 0;
            s32_ref_line(e->payload, e->payload_len, 0u, &lr);
            if (!lr.ok || lr.ret != 1) return 0;
            if (lr.max_read >= e->payload_len || lr.max_read + 1u != e->payload_len)
                return 0;
            if (lr.advance != e->aux[0] || lr.max_read != e->aux[2]) return 0;
            ++line_n;
        } else {
            return 0;
        }
    }
    if (at != size) return 0;
    if (gbal_n == 0u && block_n == 0u && line_n == 0u) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        S32Entry *e = &pack->entries[i];
        uint32_t k = e->kind;
        uint32_t b;
        if (k >= 4u) return 0;
        if (pack->kind_start[k] == S32_HASH_NIL) pack->kind_start[k] = (uint16_t)i;
        ++pack->kind_count[k];
        {
            uint32_t kl = s32_entry_keylen(e);
            if (kl >= 1u && kl <= 8u)
                pack->kind_keylen_mask[k] |= (uint16_t)(1u << (kl - 1u));
            b = s32_hash_slot(k, e->payload, kl);
        }
        pack->hash_next[i] = pack->hash_head[b];
        pack->hash_head[b] = (uint16_t)i;
    }
    pack->image = image;
    pack->size = size;
    pack->count = count;
    return 1;
}

static const uint8_t *s32_pack_match_line(const S32Pack *pack,
                                          const uint8_t *src, uint32_t avail,
                                          const S32Entry **found)
{
    uint32_t max_l, best_i = UINT32_MAX;
    const S32Entry *best = NULL;
    if (!pack || !pack->image || !src || !found || !avail) return NULL;
    max_l = avail < 8u ? avail : 8u;
    for (uint32_t l = 1u; l <= max_l; ++l) {
        uint32_t b;
        if (!s32_keylen_present(pack, S32_KIND_LINE, l)) continue;
        b = s32_hash_slot(S32_KIND_LINE, src, l);
        for (uint16_t idx = pack->hash_head[b]; idx != S32_HASH_NIL;
             idx = pack->hash_next[idx]) {
            const S32Entry *e = &pack->entries[idx];
            if (e->kind != S32_KIND_LINE) continue;
            if (s32_entry_keylen(e) != l) continue;
            if (e->payload_len > avail) continue;
            if (memcmp(src, e->payload, e->payload_len) != 0) continue;
            if ((uint32_t)idx < best_i) { best_i = idx; best = e; }
        }
    }
    if (!best) return NULL;
    *found = best;
    return best->payload;
}

static const S32Entry *s32_pack_match_string(const S32Pack *pack, uint32_t kind,
                                             const uint8_t *src, uint32_t avail,
                                             uint32_t str_len,
                                             uint32_t mbcs,
                                             const uint8_t leadmask[32])
{
    uint32_t max_l, best_i = UINT32_MAX;
    const S32Entry *best = NULL;
    if (!pack || !pack->image || !src || kind == S32_KIND_LINE || !avail)
        return NULL;
    max_l = avail < 8u ? avail : 8u;
    for (uint32_t l = 1u; l <= max_l; ++l) {
        uint32_t b;
        if (!s32_keylen_present(pack, kind, l)) continue;
        b = s32_hash_slot(kind, src, l);
        for (uint16_t idx = pack->hash_head[b]; idx != S32_HASH_NIL;
             idx = pack->hash_next[idx]) {
            const S32Entry *e = &pack->entries[idx];
            if (e->kind != kind) continue;
            if (s32_entry_keylen(e) != l) continue;
            if (kind == S32_KIND_GBAL) {
                if (e->aux[2] != mbcs) continue;
            } else {
                if (e->aux[3] != str_len || e->aux[4] != mbcs) continue;
            }
            if (e->payload_len > avail) continue;
            if (memcmp(src, e->payload, e->payload_len) != 0) continue;
            if (memcmp(e->leadmask, leadmask, 32u) != 0) continue;
            if ((uint32_t)idx < best_i) { best_i = idx; best = e; }
        }
    }
    return best;
}

#endif
