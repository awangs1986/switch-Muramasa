/*
 * save_state.c - standalone deterministic save serialization and fail-closed
 * restore for the script VM fixtures (PLAN B tickets 32 and 33).
 */
#include "save_state.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* SHA-256 (FIPS 180-4), self-contained and dependency-free.          */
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

void save_state_sha256(const uint8_t *data, size_t size,
                       uint8_t out[SAVE_SHA256_SIZE])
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
/* CRC32 (IEEE 802.3, reflected polynomial 0xEDB88320).               */
/* ------------------------------------------------------------------ */

uint32_t save_state_crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;

    if (data == NULL) return 0u;
    for (i = 0u; i < size; ++i) {
        unsigned bit;
        crc ^= (uint32_t)data[i];
        for (bit = 0u; bit < 8u; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

const char *save_state_status_name(SaveStatus status)
{
    switch (status) {
    case SAVE_OK: return "OK";
    case SAVE_ERR_ARGUMENT: return "ARGUMENT";
    case SAVE_ERR_BUFFER_TOO_SMALL: return "BUFFER_TOO_SMALL";
    case SAVE_ERR_MISSING_PACKAGE: return "MISSING_PACKAGE";
    case SAVE_ERR_FORMAT_VERSION: return "FORMAT_VERSION";
    case SAVE_ERR_VERSION_MISMATCH: return "VERSION_MISMATCH";
    case SAVE_ERR_SOURCE_MISMATCH: return "SOURCE_MISMATCH";
    case SAVE_ERR_MAPPING_INVALID: return "MAPPING_INVALID";
    case SAVE_ERR_TRUNCATED: return "TRUNCATED";
    case SAVE_ERR_BAD_MAGIC: return "BAD_MAGIC";
    case SAVE_ERR_CRC_MISMATCH: return "CRC_MISMATCH";
    case SAVE_ERR_CORRUPT: return "CORRUPT";
    case SAVE_ERR_SLOT_INVALID: return "SLOT_INVALID";
    case SAVE_ERR_NOT_FOUND: return "NOT_FOUND";
    case SAVE_ERR_WAIT_MISMATCH: return "WAIT_MISMATCH";
    case SAVE_ERR_END_OF_SCRIPT: return "END_OF_SCRIPT";
    case SAVE_ERR_INVALID_STATE: return "INVALID_STATE";
    default: return "UNKNOWN";
    }
}

/* ------------------------------------------------------------------ */
/* Little-endian helpers and bounded writer/reader.                   */
/* ------------------------------------------------------------------ */

static const uint8_t k_magic[8] = {
    'M', 'V', 'S', 'V', 'S', 'A', 'V', 'E'
};

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void put_u64(uint8_t *p, uint64_t v)
{
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        p[i] = (uint8_t)(v >> (8u * i));
    }
}

static uint64_t get_u64(const uint8_t *p)
{
    uint64_t v = 0u;
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        v |= ((uint64_t)p[i]) << (8u * i);
    }
    return v;
}

typedef struct SaveWriter {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    int failed;
} SaveWriter;

static void w_bytes(SaveWriter *w, const void *src, size_t n)
{
    if (w->failed) return;
    if (w->pos > w->cap || n > w->cap - w->pos) {
        w->failed = 1;
        return;
    }
    if (n != 0u) memcpy(w->buf + w->pos, src, n);
    w->pos += n;
}

static void w_u32(SaveWriter *w, uint32_t v)
{
    uint8_t b[4];
    put_u32(b, v);
    w_bytes(w, b, sizeof(b));
}

static void w_u64(SaveWriter *w, uint64_t v)
{
    uint8_t b[8];
    put_u64(b, v);
    w_bytes(w, b, sizeof(b));
}

static void w_i64(SaveWriter *w, int64_t v)
{
    uint64_t u;
    memcpy(&u, &v, sizeof(u));
    w_u64(w, u);
}

static void w_string(SaveWriter *w, const char *s)
{
    size_t len = strlen(s);
    w_u32(w, (uint32_t)len);
    w_bytes(w, s, len);
}

typedef struct SaveReader {
    const uint8_t *buf;
    size_t size;
    size_t pos;
    int failed;
} SaveReader;

static const uint8_t *r_take(SaveReader *r, size_t n)
{
    const uint8_t *p;
    if (r->failed) return NULL;
    if (r->pos > r->size || n > r->size - r->pos) {
        r->failed = 1;
        return NULL;
    }
    p = r->buf + r->pos;
    r->pos += n;
    return p;
}

static uint32_t r_u32(SaveReader *r)
{
    const uint8_t *p = r_take(r, 4u);
    return p == NULL ? 0u : get_u32(p);
}

static uint64_t r_u64(SaveReader *r)
{
    const uint8_t *p = r_take(r, 8u);
    return p == NULL ? 0u : get_u64(p);
}

static int64_t r_i64(SaveReader *r)
{
    uint64_t u = r_u64(r);
    int64_t v;
    memcpy(&v, &u, sizeof(v));
    return v;
}

static void r_string(SaveReader *r, char *out, size_t cap)
{
    uint32_t len;
    const uint8_t *p;

    if (r->failed) return;
    len = r_u32(r);
    if (r->failed) return;
    if ((size_t)len >= cap) {
        r->failed = 1;
        return;
    }
    p = r_take(r, (size_t)len);
    if (p == NULL) return;
    if (len != 0u && memchr(p, 0, (size_t)len) != NULL) {
        r->failed = 1;
        return;
    }
    if (len != 0u) memcpy(out, p, (size_t)len);
    out[len] = '\0';
}

/* ------------------------------------------------------------------ */
/* Semantic validation and mapping helpers.                           */
/* ------------------------------------------------------------------ */

static int string_terminated(const char *s, size_t cap)
{
    size_t i;
    for (i = 0u; i < cap; ++i) {
        if (s[i] == '\0') return 1;
    }
    return 0;
}

static int slot_id_valid(uint32_t slot_id)
{
    return slot_id == SAVE_SLOT_ORDINARY || slot_id == SAVE_SLOT_QUICK;
}

static SaveStatus validate_map_basic(const SaveSourceMap *map,
                                     const SavePackageInfo *id)
{
    uint32_t i;

    if (map == NULL || map->spans == NULL || map->span_count == 0u) {
        return SAVE_ERR_MAPPING_INVALID;
    }
    if (map->source_size != id->source_size ||
        map->converted_size != id->converted_size) {
        return SAVE_ERR_MAPPING_INVALID;
    }
    for (i = 0u; i < map->span_count; ++i) {
        const SaveSourceSpan *sp = &map->spans[i];
        if (sp->statement_no == 0u ||
            sp->orig_len == 0u || sp->converted_len == 0u) {
            return SAVE_ERR_MAPPING_INVALID;
        }
        if (sp->orig_offset > map->source_size ||
            sp->orig_len > map->source_size - sp->orig_offset) {
            return SAVE_ERR_MAPPING_INVALID;
        }
        if (sp->converted_offset > map->converted_size ||
            sp->converted_len > map->converted_size - sp->converted_offset) {
            return SAVE_ERR_MAPPING_INVALID;
        }
        if (i > 0u) {
            const SaveSourceSpan *prev = &map->spans[i - 1u];
            if (sp->statement_no <= prev->statement_no ||
                sp->orig_offset <= prev->orig_offset ||
                sp->converted_offset <= prev->converted_offset) {
                return SAVE_ERR_MAPPING_INVALID;
            }
        }
    }
    return SAVE_OK;
}

static int find_span_exact(const SaveSourceMap *map, uint32_t statement_no,
                           uint32_t orig_offset, uint32_t converted_offset)
{
    uint32_t i;
    for (i = 0u; i < map->span_count; ++i) {
        const SaveSourceSpan *sp = &map->spans[i];
        if (sp->statement_no == statement_no) {
            if (sp->orig_offset == orig_offset &&
                sp->converted_offset == converted_offset) {
                return (int)i;
            }
            return -1;
        }
        if (sp->statement_no > statement_no) break;
    }
    return -1;
}

static int find_span_by_stmt_orig(const SaveSourceMap *map,
                                  uint32_t statement_no, uint32_t orig_offset)
{
    uint32_t i;
    for (i = 0u; i < map->span_count; ++i) {
        const SaveSourceSpan *sp = &map->spans[i];
        if (sp->statement_no == statement_no) {
            return sp->orig_offset == orig_offset ? (int)i : -1;
        }
        if (sp->statement_no > statement_no) break;
    }
    return -1;
}

SaveStatus save_state_validate(const SaveState *s)
{
    uint32_t i;

    if (s == NULL) return SAVE_ERR_ARGUMENT;

    if (s->identity.package_id == 0u ||
        s->identity.package_version == 0u ||
        s->identity.script_id == 0u ||
        s->identity.script_version == 0u ||
        s->identity.source_size == 0u ||
        s->identity.converted_size == 0u) {
        return SAVE_ERR_INVALID_STATE;
    }
    if (s->instance_id == 0u || s->generation == 0u) {
        return SAVE_ERR_INVALID_STATE;
    }
    if (!string_terminated(s->sentence, SAVE_TEXT_CAP)) {
        return SAVE_ERR_INVALID_STATE;
    }

    if (s->origin.statement_no == 0u ||
        s->origin.orig_offset >= s->identity.source_size ||
        s->origin.converted_offset >= s->identity.converted_size) {
        return SAVE_ERR_INVALID_STATE;
    }
    if (s->origin.next_statement_no == 0u) {
        if (s->origin.next_orig_offset != 0u ||
            s->origin.next_converted_offset != 0u) {
            return SAVE_ERR_INVALID_STATE;
        }
    } else {
        if (s->origin.next_statement_no == s->origin.statement_no ||
            s->origin.next_orig_offset >= s->identity.source_size ||
            s->origin.next_converted_offset >= s->identity.converted_size) {
            return SAVE_ERR_INVALID_STATE;
        }
    }

    if (!string_terminated(s->background.name, SAVE_NAME_CAP)) {
        return SAVE_ERR_INVALID_STATE;
    }
    if (s->background.layer_count > SAVE_MAX_LAYERS) {
        return SAVE_ERR_INVALID_STATE;
    }
    for (i = 0u; i < s->background.layer_count; ++i) {
        const SaveLayer *layer = &s->background.layers[i];
        if (!string_terminated(layer->name, SAVE_NAME_CAP)) {
            return SAVE_ERR_INVALID_STATE;
        }
        if (layer->visible > 1u || layer->opacity > 1000u) {
            return SAVE_ERR_INVALID_STATE;
        }
    }

    if (s->variable_count > SAVE_MAX_VARIABLES) {
        return SAVE_ERR_INVALID_STATE;
    }
    for (i = 0u; i < s->variable_count; ++i) {
        const SaveVariable *var = &s->variables[i];
        uint32_t j;
        if (var->id == 0u || var->name[0] == '\0' ||
            !string_terminated(var->name, SAVE_NAME_CAP)) {
            return SAVE_ERR_INVALID_STATE;
        }
        for (j = 0u; j < i; ++j) {
            if (s->variables[j].id == var->id ||
                strcmp(s->variables[j].name, var->name) == 0) {
                return SAVE_ERR_INVALID_STATE;
            }
        }
    }

    if (s->stack_depth > SAVE_MAX_STACK) {
        return SAVE_ERR_INVALID_STATE;
    }
    for (i = 0u; i < s->stack_depth; ++i) {
        const SaveCallFrame *f = &s->stack[i];
        if (f->script_id == 0u || f->script_version == 0u ||
            f->statement_no == 0u) {
            return SAVE_ERR_INVALID_STATE;
        }
        if (f->script_id == s->identity.script_id) {
            if (f->script_version != s->identity.script_version) {
                return SAVE_ERR_INVALID_STATE;
            }
            if (f->orig_offset >= s->identity.source_size ||
                f->converted_offset >= s->identity.converted_size) {
                return SAVE_ERR_INVALID_STATE;
            }
        }
        if (f->return_statement_no == 0u) {
            if (f->return_orig_offset != 0u ||
                f->return_converted_offset != 0u) {
                return SAVE_ERR_INVALID_STATE;
            }
        } else if (f->script_id == s->identity.script_id) {
            if (f->return_orig_offset >= s->identity.source_size ||
                f->return_converted_offset >= s->identity.converted_size) {
                return SAVE_ERR_INVALID_STATE;
            }
        }
    }

    if (s->history_count > SAVE_MAX_HISTORY) {
        return SAVE_ERR_INVALID_STATE;
    }
    for (i = 0u; i < s->history_count; ++i) {
        const SaveHistoryEntry *h = &s->history[i];
        if (h->statement_no == 0u ||
            h->orig_offset >= s->identity.source_size ||
            h->converted_offset >= s->identity.converted_size ||
            h->branch_taken > 1u) {
            return SAVE_ERR_INVALID_STATE;
        }
    }

    if (s->branch.boolean_reg > 1u || s->branch.branch_taken > 1u) {
        return SAVE_ERR_INVALID_STATE;
    }
    if (s->branch.target_statement == 0u) {
        if (s->branch.target_orig_offset != 0u) {
            return SAVE_ERR_INVALID_STATE;
        }
    } else if (s->branch.target_orig_offset >= s->identity.source_size) {
        return SAVE_ERR_INVALID_STATE;
    }

    if (s->wait.kind > (uint32_t)SAVE_WAIT_RESOURCE) {
        return SAVE_ERR_INVALID_STATE;
    }
    switch (s->wait.kind) {
    case SAVE_WAIT_NONE:
        if (s->wait.timer_ticks != 0u || s->wait.resource_id != 0u ||
            s->wait.ack_pending != 0u || s->wait.input_mask != 0u ||
            s->wait.pending_seq != 0u) {
            return SAVE_ERR_INVALID_STATE;
        }
        break;
    case SAVE_WAIT_ACK:
        if (s->wait.timer_ticks != 0u || s->wait.resource_id != 0u ||
            s->wait.ack_pending == 0u || s->wait.ack_pending > 1u ||
            s->wait.input_mask != 0u || s->wait.pending_seq == 0u ||
            s->wait.instance_id == 0u || s->wait.generation == 0u) {
            return SAVE_ERR_INVALID_STATE;
        }
        break;
    case SAVE_WAIT_INPUT:
        if (s->wait.timer_ticks != 0u || s->wait.resource_id != 0u ||
            s->wait.ack_pending != 0u || s->wait.input_mask == 0u ||
            s->wait.pending_seq != 0u ||
            s->wait.instance_id == 0u || s->wait.generation == 0u) {
            return SAVE_ERR_INVALID_STATE;
        }
        break;
    case SAVE_WAIT_TIMER:
        if (s->wait.timer_ticks == 0u || s->wait.resource_id != 0u ||
            s->wait.ack_pending != 0u || s->wait.input_mask != 0u ||
            s->wait.pending_seq != 0u) {
            return SAVE_ERR_INVALID_STATE;
        }
        break;
    case SAVE_WAIT_RESOURCE:
        if (s->wait.timer_ticks != 0u || s->wait.resource_id == 0u ||
            s->wait.ack_pending != 0u || s->wait.input_mask != 0u ||
            s->wait.pending_seq != 0u) {
            return SAVE_ERR_INVALID_STATE;
        }
        break;
    default:
        return SAVE_ERR_INVALID_STATE;
    }

    return SAVE_OK;
}

void save_state_init(SaveState *state)
{
    if (state != NULL) memset(state, 0, sizeof(*state));
}

/* ------------------------------------------------------------------ */
/* Deterministic encode / fail-closed restore.                        */
/* ------------------------------------------------------------------ */

static void write_payload(SaveWriter *w, const SaveState *s)
{
    uint32_t i;

    w_u32(w, s->identity.package_id);
    w_u32(w, s->identity.package_version);
    w_u32(w, s->identity.script_id);
    w_u32(w, s->identity.script_version);
    w_u32(w, s->identity.rewrite_rule_version);
    w_u32(w, s->identity.source_size);
    w_u32(w, s->identity.converted_size);
    w_bytes(w, s->identity.source_sha256, SAVE_SHA256_SIZE);

    w_u32(w, s->origin.orig_offset);
    w_u32(w, s->origin.converted_offset);
    w_u32(w, s->origin.statement_no);
    w_u32(w, s->origin.next_orig_offset);
    w_u32(w, s->origin.next_converted_offset);
    w_u32(w, s->origin.next_statement_no);

    w_u32(w, s->text_id);
    w_string(w, s->sentence);

    w_u32(w, s->background.background_id);
    w_u32(w, s->background.effect_id);
    w_u32(w, s->background.canvas_width);
    w_u32(w, s->background.canvas_height);
    w_u64(w, s->background.gate_mask);
    w_string(w, s->background.name);
    w_u32(w, s->background.layer_count);
    for (i = 0u; i < s->background.layer_count; ++i) {
        const SaveLayer *layer = &s->background.layers[i];
        w_u32(w, layer->layer_id);
        w_u32(w, layer->resource_id);
        w_u32(w, layer->z_order);
        w_u32(w, layer->visible);
        w_u32(w, layer->opacity);
        w_u32(w, layer->effect_id);
        w_string(w, layer->name);
    }

    w_u32(w, s->variable_count);
    for (i = 0u; i < s->variable_count; ++i) {
        const SaveVariable *var = &s->variables[i];
        w_u32(w, var->id);
        w_u32(w, var->type);
        w_i64(w, var->value);
        w_string(w, var->name);
    }

    w_u32(w, s->stack_depth);
    for (i = 0u; i < s->stack_depth; ++i) {
        const SaveCallFrame *f = &s->stack[i];
        w_u32(w, f->script_id);
        w_u32(w, f->script_version);
        w_u32(w, f->function_id);
        w_u32(w, f->orig_offset);
        w_u32(w, f->converted_offset);
        w_u32(w, f->statement_no);
        w_u32(w, f->return_orig_offset);
        w_u32(w, f->return_converted_offset);
        w_u32(w, f->return_statement_no);
    }

    w_u32(w, s->history_count);
    for (i = 0u; i < s->history_count; ++i) {
        const SaveHistoryEntry *h = &s->history[i];
        w_u32(w, h->statement_no);
        w_u32(w, h->orig_offset);
        w_u32(w, h->converted_offset);
        w_u32(w, h->branch_taken);
    }

    w_u32(w, s->branch.boolean_reg);
    w_u32(w, s->branch.last_branch_statement);
    w_u32(w, s->branch.branch_taken);
    w_u32(w, s->branch.target_statement);
    w_u32(w, s->branch.target_orig_offset);

    w_u64(w, s->logic_time);
    w_u64(w, s->native_steps);
    w_u64(w, s->pending_cmd_seq);
    w_u64(w, s->next_sequence);
    w_u64(w, s->commit_order);
    w_u64(w, s->instance_id);
    w_u64(w, s->generation);

    w_u32(w, s->wait.kind);
    w_u32(w, s->wait.timer_ticks);
    w_u32(w, s->wait.resource_id);
    w_u32(w, s->wait.ack_pending);
    w_u64(w, s->wait.input_mask);
    w_u64(w, s->wait.pending_seq);
    w_u64(w, s->wait.instance_id);
    w_u64(w, s->wait.generation);
}

static void read_payload(SaveReader *r, SaveState *s)
{
    uint32_t i;

    memset(s, 0, sizeof(*s));

    s->identity.package_id = r_u32(r);
    s->identity.package_version = r_u32(r);
    s->identity.script_id = r_u32(r);
    s->identity.script_version = r_u32(r);
    s->identity.rewrite_rule_version = r_u32(r);
    s->identity.source_size = r_u32(r);
    s->identity.converted_size = r_u32(r);
    {
        const uint8_t *p = r_take(r, SAVE_SHA256_SIZE);
        if (p != NULL) memcpy(s->identity.source_sha256, p, SAVE_SHA256_SIZE);
    }

    s->origin.orig_offset = r_u32(r);
    s->origin.converted_offset = r_u32(r);
    s->origin.statement_no = r_u32(r);
    s->origin.next_orig_offset = r_u32(r);
    s->origin.next_converted_offset = r_u32(r);
    s->origin.next_statement_no = r_u32(r);

    s->text_id = r_u32(r);
    r_string(r, s->sentence, SAVE_TEXT_CAP);

    s->background.background_id = r_u32(r);
    s->background.effect_id = r_u32(r);
    s->background.canvas_width = r_u32(r);
    s->background.canvas_height = r_u32(r);
    s->background.gate_mask = r_u64(r);
    r_string(r, s->background.name, SAVE_NAME_CAP);
    s->background.layer_count = r_u32(r);
    if (r->failed || s->background.layer_count > SAVE_MAX_LAYERS) {
        r->failed = 1;
        return;
    }
    for (i = 0u; i < s->background.layer_count; ++i) {
        SaveLayer *layer = &s->background.layers[i];
        layer->layer_id = r_u32(r);
        layer->resource_id = r_u32(r);
        layer->z_order = r_u32(r);
        layer->visible = r_u32(r);
        layer->opacity = r_u32(r);
        layer->effect_id = r_u32(r);
        r_string(r, layer->name, SAVE_NAME_CAP);
    }

    s->variable_count = r_u32(r);
    if (r->failed || s->variable_count > SAVE_MAX_VARIABLES) {
        r->failed = 1;
        return;
    }
    for (i = 0u; i < s->variable_count; ++i) {
        SaveVariable *var = &s->variables[i];
        var->id = r_u32(r);
        var->type = r_u32(r);
        var->value = r_i64(r);
        r_string(r, var->name, SAVE_NAME_CAP);
    }

    s->stack_depth = r_u32(r);
    if (r->failed || s->stack_depth > SAVE_MAX_STACK) {
        r->failed = 1;
        return;
    }
    for (i = 0u; i < s->stack_depth; ++i) {
        SaveCallFrame *f = &s->stack[i];
        f->script_id = r_u32(r);
        f->script_version = r_u32(r);
        f->function_id = r_u32(r);
        f->orig_offset = r_u32(r);
        f->converted_offset = r_u32(r);
        f->statement_no = r_u32(r);
        f->return_orig_offset = r_u32(r);
        f->return_converted_offset = r_u32(r);
        f->return_statement_no = r_u32(r);
    }

    s->history_count = r_u32(r);
    if (r->failed || s->history_count > SAVE_MAX_HISTORY) {
        r->failed = 1;
        return;
    }
    for (i = 0u; i < s->history_count; ++i) {
        SaveHistoryEntry *h = &s->history[i];
        h->statement_no = r_u32(r);
        h->orig_offset = r_u32(r);
        h->converted_offset = r_u32(r);
        h->branch_taken = r_u32(r);
    }

    s->branch.boolean_reg = r_u32(r);
    s->branch.last_branch_statement = r_u32(r);
    s->branch.branch_taken = r_u32(r);
    s->branch.target_statement = r_u32(r);
    s->branch.target_orig_offset = r_u32(r);

    s->logic_time = r_u64(r);
    s->native_steps = r_u64(r);
    s->pending_cmd_seq = r_u64(r);
    s->next_sequence = r_u64(r);
    s->commit_order = r_u64(r);
    s->instance_id = r_u64(r);
    s->generation = r_u64(r);

    s->wait.kind = r_u32(r);
    s->wait.timer_ticks = r_u32(r);
    s->wait.resource_id = r_u32(r);
    s->wait.ack_pending = r_u32(r);
    s->wait.input_mask = r_u64(r);
    s->wait.pending_seq = r_u64(r);
    s->wait.instance_id = r_u64(r);
    s->wait.generation = r_u64(r);
}

SaveStatus save_state_encode(uint32_t slot_id, const SaveState *state,
                             uint8_t *out, size_t out_cap, size_t *out_len)
{
    SaveStatus status;
    uint8_t tmp[SAVE_MAX_ENCODED_SIZE];
    SaveWriter w;
    uint32_t payload_size;
    uint32_t total_size;

    if (state == NULL || out == NULL || out_len == NULL) {
        return SAVE_ERR_ARGUMENT;
    }
    if (!slot_id_valid(slot_id)) return SAVE_ERR_SLOT_INVALID;
    status = save_state_validate(state);
    if (status != SAVE_OK) return status;

    memset(tmp, 0, SAVE_HEADER_SIZE);
    w.buf = tmp + SAVE_HEADER_SIZE;
    w.cap = SAVE_MAX_ENCODED_SIZE - SAVE_HEADER_SIZE;
    w.pos = 0u;
    w.failed = 0;
    write_payload(&w, state);
    if (w.failed) return SAVE_ERR_BUFFER_TOO_SMALL;
    if (w.pos > (size_t)(SAVE_MAX_ENCODED_SIZE - SAVE_HEADER_SIZE)) {
        return SAVE_ERR_BUFFER_TOO_SMALL;
    }
    payload_size = (uint32_t)w.pos;
    total_size = SAVE_HEADER_SIZE + payload_size;
    if (total_size > SAVE_MAX_ENCODED_SIZE) {
        return SAVE_ERR_BUFFER_TOO_SMALL;
    }

    memcpy(tmp + SAVE_HDR_OFF_MAGIC, k_magic, sizeof(k_magic));
    put_u32(tmp + SAVE_HDR_OFF_FORMAT_VERSION, SAVE_FORMAT_VERSION);
    put_u32(tmp + SAVE_HDR_OFF_HEADER_SIZE, SAVE_HEADER_SIZE);
    put_u32(tmp + SAVE_HDR_OFF_TOTAL_SIZE, total_size);
    put_u32(tmp + SAVE_HDR_OFF_SLOT_ID, slot_id);
    put_u32(tmp + SAVE_HDR_OFF_FLAGS, 0u);
    put_u32(tmp + SAVE_HDR_OFF_PAYLOAD_SIZE, payload_size);
    put_u32(tmp + SAVE_HDR_OFF_PAYLOAD_CRC,
            save_state_crc32(tmp + SAVE_HEADER_SIZE, (size_t)payload_size));
    put_u32(tmp + SAVE_HDR_OFF_RESERVED0, 0u);
    put_u32(tmp + SAVE_HDR_OFF_RESERVED1, 0u);
    put_u32(tmp + SAVE_HDR_OFF_HEADER_CRC,
            save_state_crc32(tmp, SAVE_HDR_OFF_HEADER_CRC));

    if (out_cap < (size_t)total_size) return SAVE_ERR_BUFFER_TOO_SMALL;
    memcpy(out, tmp, (size_t)total_size);
    *out_len = (size_t)total_size;
    return SAVE_OK;
}

static void fill_report(SaveRestoreReport *report, SaveStatus status,
                        uint32_t slot_id, const SaveState *state,
                        uint32_t kept_original)
{
    if (report == NULL) return;
    memset(report, 0, sizeof(*report));
    report->status = status;
    report->slot_id = slot_id;
    report->kept_original = kept_original;
    if (state != NULL) {
        report->statement_no = state->origin.statement_no;
        report->orig_offset = state->origin.orig_offset;
        report->converted_offset = state->origin.converted_offset;
        report->wait_kind = state->wait.kind;
        report->wait_input_mask = state->wait.input_mask;
        report->pending_cmd_seq = state->pending_cmd_seq;
        report->logic_time = state->logic_time;
    }
}

static SaveStatus validate_context_and_mapping(const SaveState *s,
                                               const SaveRestoreContext *ctx)
{
    const SavePackageInfo *pkg;
    const SaveSourceMap *map;
    uint32_t i;
    int idx;

    if (ctx == NULL) return SAVE_ERR_ARGUMENT;
    pkg = ctx->package;
    if (pkg == NULL) return SAVE_ERR_MISSING_PACKAGE;

    if (pkg->package_id != s->identity.package_id ||
        pkg->package_version != s->identity.package_version ||
        pkg->script_id != s->identity.script_id ||
        pkg->script_version != s->identity.script_version ||
        pkg->rewrite_rule_version != s->identity.rewrite_rule_version) {
        return SAVE_ERR_VERSION_MISMATCH;
    }
    if (pkg->source_size != s->identity.source_size ||
        pkg->converted_size != s->identity.converted_size ||
        memcmp(pkg->source_sha256, s->identity.source_sha256,
               SAVE_SHA256_SIZE) != 0) {
        return SAVE_ERR_SOURCE_MISMATCH;
    }

    map = ctx->map;
    if (validate_map_basic(map, &s->identity) != SAVE_OK) {
        return SAVE_ERR_MAPPING_INVALID;
    }
    if (find_span_exact(map, s->origin.statement_no,
                        s->origin.orig_offset,
                        s->origin.converted_offset) < 0) {
        return SAVE_ERR_MAPPING_INVALID;
    }
    if (s->origin.next_statement_no != 0u &&
        find_span_exact(map, s->origin.next_statement_no,
                        s->origin.next_orig_offset,
                        s->origin.next_converted_offset) < 0) {
        return SAVE_ERR_MAPPING_INVALID;
    }

    for (i = 0u; i < s->stack_depth; ++i) {
        const SaveCallFrame *f = &s->stack[i];
        if (f->script_id != s->identity.script_id) continue;
        if (find_span_exact(map, f->statement_no,
                            f->orig_offset, f->converted_offset) < 0) {
            return SAVE_ERR_MAPPING_INVALID;
        }
        if (f->return_statement_no != 0u &&
            find_span_exact(map, f->return_statement_no,
                            f->return_orig_offset,
                            f->return_converted_offset) < 0) {
            return SAVE_ERR_MAPPING_INVALID;
        }
    }

    if (s->branch.target_statement != 0u) {
        idx = find_span_by_stmt_orig(map, s->branch.target_statement,
                                     s->branch.target_orig_offset);
        if (idx < 0) return SAVE_ERR_MAPPING_INVALID;
    }

    return SAVE_OK;
}

SaveStatus save_state_restore(const uint8_t *bytes, size_t len,
                              const SaveRestoreContext *ctx,
                              SaveState *inout_state,
                              SaveRestoreReport *out_report)
{
    SaveStatus status = SAVE_OK;
    SaveState tmp;
    SaveReader r;
    uint32_t header_slot = 0u;
    uint32_t format_version;
    uint32_t header_size;
    uint32_t total_size;
    uint32_t payload_size;
    uint32_t stored_total;
    uint32_t flags;

    memset(&tmp, 0, sizeof(tmp));
    if (bytes == NULL || inout_state == NULL) {
        fill_report(out_report, SAVE_ERR_ARGUMENT, 0u, inout_state, 1u);
        return SAVE_ERR_ARGUMENT;
    }
    if (len < (size_t)SAVE_HEADER_SIZE) {
        fill_report(out_report, SAVE_ERR_TRUNCATED, 0u, inout_state, 1u);
        return SAVE_ERR_TRUNCATED;
    }
    if (memcmp(bytes + SAVE_HDR_OFF_MAGIC, k_magic, sizeof(k_magic)) != 0) {
        fill_report(out_report, SAVE_ERR_BAD_MAGIC, 0u, inout_state, 1u);
        return SAVE_ERR_BAD_MAGIC;
    }

    header_slot = get_u32(bytes + SAVE_HDR_OFF_SLOT_ID);
    format_version = get_u32(bytes + SAVE_HDR_OFF_FORMAT_VERSION);
    header_size = get_u32(bytes + SAVE_HDR_OFF_HEADER_SIZE);
    stored_total = get_u32(bytes + SAVE_HDR_OFF_TOTAL_SIZE);
    payload_size = get_u32(bytes + SAVE_HDR_OFF_PAYLOAD_SIZE);
    flags = get_u32(bytes + SAVE_HDR_OFF_FLAGS);

    if (format_version != SAVE_FORMAT_VERSION) {
        status = SAVE_ERR_FORMAT_VERSION;
    } else if (header_size != SAVE_HEADER_SIZE) {
        status = SAVE_ERR_CORRUPT;
    } else if (payload_size > SAVE_MAX_ENCODED_SIZE - SAVE_HEADER_SIZE) {
        status = SAVE_ERR_CORRUPT;
    } else {
        total_size = SAVE_HEADER_SIZE + payload_size;
        if (stored_total != total_size) {
            status = SAVE_ERR_CORRUPT;
        } else if (len < (size_t)total_size) {
            status = SAVE_ERR_TRUNCATED;
        } else if (len > (size_t)total_size) {
            status = SAVE_ERR_CORRUPT;
        } else if (save_state_crc32(bytes, SAVE_HDR_OFF_HEADER_CRC) !=
                   get_u32(bytes + SAVE_HDR_OFF_HEADER_CRC)) {
            status = SAVE_ERR_CRC_MISMATCH;
        } else if (flags != 0u ||
                   get_u32(bytes + SAVE_HDR_OFF_RESERVED0) != 0u ||
                   get_u32(bytes + SAVE_HDR_OFF_RESERVED1) != 0u) {
            status = SAVE_ERR_CORRUPT;
        } else if (!slot_id_valid(header_slot)) {
            status = SAVE_ERR_SLOT_INVALID;
        } else if (save_state_crc32(bytes + SAVE_HEADER_SIZE,
                                    (size_t)payload_size) !=
                   get_u32(bytes + SAVE_HDR_OFF_PAYLOAD_CRC)) {
            status = SAVE_ERR_CRC_MISMATCH;
        } else {
            r.buf = bytes + SAVE_HEADER_SIZE;
            r.size = (size_t)payload_size;
            r.pos = 0u;
            r.failed = 0;
            read_payload(&r, &tmp);
            if (r.failed || r.pos != (size_t)payload_size) {
                status = SAVE_ERR_CORRUPT;
            } else if (save_state_validate(&tmp) != SAVE_OK) {
                status = SAVE_ERR_CORRUPT;
            } else {
                status = validate_context_and_mapping(&tmp, ctx);
            }
        }
    }

    if (status == SAVE_OK) {
        *inout_state = tmp;
        fill_report(out_report, SAVE_OK, header_slot, &tmp, 0u);
        return SAVE_OK;
    }
    fill_report(out_report, status, header_slot, inout_state, 1u);
    return status;
}

/* ------------------------------------------------------------------ */
/* In-memory ordinary/quick slot images.                              */
/* ------------------------------------------------------------------ */

void save_state_slot_store_init(SaveSlotStore *store)
{
    if (store != NULL) memset(store, 0, sizeof(*store));
}

static uint8_t *slot_bytes_mut(SaveSlotStore *store, uint32_t slot_id)
{
    return slot_id == SAVE_SLOT_ORDINARY ? store->ordinary : store->quick;
}

static const uint8_t *slot_bytes_const(const SaveSlotStore *store,
                                       uint32_t slot_id)
{
    return slot_id == SAVE_SLOT_ORDINARY ? store->ordinary : store->quick;
}

static uint32_t *slot_size_mut(SaveSlotStore *store, uint32_t slot_id)
{
    return slot_id == SAVE_SLOT_ORDINARY ? &store->ordinary_size
                                         : &store->quick_size;
}

static uint32_t slot_size_const(const SaveSlotStore *store, uint32_t slot_id)
{
    return slot_id == SAVE_SLOT_ORDINARY ? store->ordinary_size
                                         : store->quick_size;
}

SaveStatus save_state_slot_write(SaveSlotStore *store, uint32_t slot_id,
                                 const SaveState *state)
{
    SaveStatus status;
    size_t len = 0u;

    if (store == NULL || state == NULL) return SAVE_ERR_ARGUMENT;
    if (!slot_id_valid(slot_id)) return SAVE_ERR_SLOT_INVALID;
    status = save_state_encode(slot_id, state,
                               slot_bytes_mut(store, slot_id),
                               SAVE_MAX_ENCODED_SIZE, &len);
    if (status == SAVE_OK) {
        *slot_size_mut(store, slot_id) = (uint32_t)len;
    }
    return status;
}

SaveStatus save_state_slot_read(const SaveSlotStore *store, uint32_t slot_id,
                                const SaveRestoreContext *ctx,
                                SaveState *inout_state,
                                SaveRestoreReport *out_report)
{
    SaveStatus status;
    uint32_t len;

    if (store == NULL || inout_state == NULL) {
        fill_report(out_report, SAVE_ERR_ARGUMENT, slot_id, inout_state, 1u);
        return SAVE_ERR_ARGUMENT;
    }
    if (!slot_id_valid(slot_id)) {
        fill_report(out_report, SAVE_ERR_SLOT_INVALID, slot_id,
                    inout_state, 1u);
        return SAVE_ERR_SLOT_INVALID;
    }
    len = slot_size_const(store, slot_id);
    if (len == 0u) {
        fill_report(out_report, SAVE_ERR_NOT_FOUND, slot_id,
                    inout_state, 1u);
        return SAVE_ERR_NOT_FOUND;
    }
    status = save_state_restore(slot_bytes_const(store, slot_id),
                                (size_t)len, ctx, inout_state, out_report);
    if (status != SAVE_OK && out_report != NULL && out_report->slot_id == 0u) {
        out_report->slot_id = slot_id;
    }
    return status;
}

SaveStatus save_state_slot_copy(SaveSlotStore *store, uint32_t from_slot,
                                uint32_t to_slot)
{
    uint32_t len;
    const uint8_t *src;
    uint8_t *dst;

    if (store == NULL) return SAVE_ERR_ARGUMENT;
    if (!slot_id_valid(from_slot) || !slot_id_valid(to_slot)) {
        return SAVE_ERR_SLOT_INVALID;
    }
    if (from_slot == to_slot) return SAVE_OK;
    len = slot_size_const(store, from_slot);
    if (len == 0u) return SAVE_ERR_NOT_FOUND;
    if (len > SAVE_MAX_ENCODED_SIZE) return SAVE_ERR_CORRUPT;
    src = slot_bytes_const(store, from_slot);
    dst = slot_bytes_mut(store, to_slot);
    memmove(dst, src, (size_t)len);
    *slot_size_mut(store, to_slot) = len;
    return SAVE_OK;
}

uint32_t save_state_slot_size(const SaveSlotStore *store, uint32_t slot_id)
{
    if (store == NULL || !slot_id_valid(slot_id)) return 0u;
    return slot_size_const(store, slot_id);
}

const uint8_t *save_state_slot_bytes(const SaveSlotStore *store,
                                     uint32_t slot_id)
{
    if (store == NULL || !slot_id_valid(slot_id)) return NULL;
    return slot_bytes_const(store, slot_id);
}

/* ------------------------------------------------------------------ */
/* Deterministic wait resume and mapped next-statement advance.       */
/* ------------------------------------------------------------------ */

SaveStatus save_state_resume(SaveState *state, uint64_t input_mask,
                             uint64_t completion_seq)
{
    if (state == NULL) return SAVE_ERR_ARGUMENT;
    switch (state->wait.kind) {
    case SAVE_WAIT_NONE:
        return SAVE_OK;
    case SAVE_WAIT_INPUT:
        if (input_mask == 0u || input_mask != state->wait.input_mask) {
            return SAVE_ERR_WAIT_MISMATCH;
        }
        memset(&state->wait, 0, sizeof(state->wait));
        return SAVE_OK;
    case SAVE_WAIT_ACK:
        if (completion_seq == 0u || completion_seq != state->wait.pending_seq) {
            return SAVE_ERR_WAIT_MISMATCH;
        }
        memset(&state->wait, 0, sizeof(state->wait));
        return SAVE_OK;
    case SAVE_WAIT_TIMER:
    case SAVE_WAIT_RESOURCE:
    default:
        return SAVE_ERR_WAIT_MISMATCH;
    }
}

SaveStatus save_state_advance(SaveState *state, const SaveSourceMap *map)
{
    SaveStatus status;
    const SaveSourceSpan *next_span;
    int idx;

    if (state == NULL || map == NULL) return SAVE_ERR_ARGUMENT;
    status = save_state_validate(state);
    if (status != SAVE_OK) return status;
    if (state->wait.kind != (uint32_t)SAVE_WAIT_NONE) {
        return SAVE_ERR_WAIT_MISMATCH;
    }
    status = validate_map_basic(map, &state->identity);
    if (status != SAVE_OK) return status;
    if (state->origin.next_statement_no == 0u) {
        return SAVE_ERR_END_OF_SCRIPT;
    }
    if (find_span_exact(map, state->origin.statement_no,
                        state->origin.orig_offset,
                        state->origin.converted_offset) < 0) {
        return SAVE_ERR_MAPPING_INVALID;
    }
    idx = find_span_exact(map, state->origin.next_statement_no,
                          state->origin.next_orig_offset,
                          state->origin.next_converted_offset);
    if (idx < 0) return SAVE_ERR_MAPPING_INVALID;
    next_span = &map->spans[(uint32_t)idx];

    {
        SaveHistoryEntry entry;
        entry.statement_no = state->origin.statement_no;
        entry.orig_offset = state->origin.orig_offset;
        entry.converted_offset = state->origin.converted_offset;
        entry.branch_taken =
            (state->branch.last_branch_statement ==
             state->origin.statement_no) ? state->branch.branch_taken : 0u;
        if (state->history_count < SAVE_MAX_HISTORY) {
            state->history[state->history_count] = entry;
            state->history_count += 1u;
        } else {
            memmove(&state->history[0], &state->history[1],
                    sizeof(SaveHistoryEntry) * (SAVE_MAX_HISTORY - 1u));
            state->history[SAVE_MAX_HISTORY - 1u] = entry;
        }
    }

    state->origin.statement_no = next_span->statement_no;
    state->origin.orig_offset = next_span->orig_offset;
    state->origin.converted_offset = next_span->converted_offset;

    if ((uint32_t)idx + 1u < map->span_count) {
        const SaveSourceSpan *following = &map->spans[(uint32_t)idx + 1u];
        state->origin.next_statement_no = following->statement_no;
        state->origin.next_orig_offset = following->orig_offset;
        state->origin.next_converted_offset = following->converted_offset;
    } else {
        state->origin.next_statement_no = 0u;
        state->origin.next_orig_offset = 0u;
        state->origin.next_converted_offset = 0u;
    }
    return SAVE_OK;
}
