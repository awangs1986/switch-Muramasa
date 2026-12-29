/* PLANB T18 real first-line reference path capture (Win64/Switch safe).
 * Included inside b04_probe.c.
 *
 * STRICT SAFETY INVARIANTS:
 * - Default OFF unless env B04_T18_REF_OUT=<path> is set.
 * - Zero raw game story text / dialogue strings emitted.
 * - Zero raw absolute host or guest pointers emitted (mapped to 1-based logical IDs).
 * - Read-only observation: never alters guest memory, waits, pacing, or script flow.
 */
#ifndef B04_T18_REF_CAPTURE_INC
#define B04_T18_REF_CAPTURE_INC

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int b04_t18_ref_on = 0;

#define T18_MAX_EVENTS   120000u
#define T18_MAX_OBJS     4096u
#define T18_MAX_NSS      64u
#define T18_MAX_CFG_SLOT 64u

#ifdef _WIN32
static CRITICAL_SECTION t18_lock;
static volatile LONG t18_lock_ready = 0;
static void t18_lock_init(void)
{
    if (InterlockedCompareExchange(&t18_lock_ready, 1, 0) == 0) {
        InitializeCriticalSection(&t18_lock);
        InterlockedExchange(&t18_lock_ready, 2);
    } else {
        while (InterlockedCompareExchange(&t18_lock_ready, 2, 2) != 2) {
            Sleep(0);
        }
    }
}
static void t18_acquire(void) { t18_lock_init(); EnterCriticalSection(&t18_lock); }
static void t18_release(void) { LeaveCriticalSection(&t18_lock); }
#else
#include <pthread.h>
static pthread_mutex_t t18_lock = PTHREAD_MUTEX_INITIALIZER;
static void t18_acquire(void) { pthread_mutex_lock(&t18_lock); }
static void t18_release(void) { pthread_mutex_unlock(&t18_lock); }
#endif

/* ---- Minimal FIPS 180-4 SHA-256 (self-contained, zero deps) ---- */
static const uint32_t t18_sha_k[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

static uint32_t t18_rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static void t18_sha256_block(uint32_t h[8], const uint8_t blk[64])
{
    uint32_t w[64], a, b, c, d, e, f, g, hh;
    for (unsigned i = 0u; i < 16u; ++i) {
        w[i] = ((uint32_t)blk[i * 4u] << 24) | ((uint32_t)blk[i * 4u + 1u] << 16) |
               ((uint32_t)blk[i * 4u + 2u] << 8) | (uint32_t)blk[i * 4u + 3u];
    }
    for (unsigned i = 16u; i < 64u; ++i) {
        uint32_t s0 = t18_rotr32(w[i - 15u], 7u) ^ t18_rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        uint32_t s1 = t18_rotr32(w[i - 2u], 17u) ^ t18_rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    a = h[0]; b = h[1]; c = h[2]; d = h[3];
    e = h[4]; f = h[5]; g = h[6]; hh = h[7];
    for (unsigned i = 0u; i < 64u; ++i) {
        uint32_t S1 = t18_rotr32(e, 6u) ^ t18_rotr32(e, 11u) ^ t18_rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + t18_sha_k[i] + w[i];
        uint32_t S0 = t18_rotr32(a, 2u) ^ t18_rotr32(a, 13u) ^ t18_rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static void t18_sha256_hex(const uint8_t *data, size_t len, char out_hex[65])
{
    static const char hex[] = "0123456789abcdef";
    uint32_t h[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };
    uint8_t tail[128];
    size_t off = 0u;
    while (off + 64u <= len) {
        t18_sha256_block(h, data + off);
        off += 64u;
    }
    size_t rem = len - off;
    memset(tail, 0, sizeof(tail));
    if (rem > 0u && data != NULL) memcpy(tail, data + off, rem);
    tail[rem] = 0x80u;
    size_t total_blk = (rem < 56u) ? 64u : 128u;
    uint64_t bits = (uint64_t)len * 8ull;
    for (unsigned i = 0u; i < 8u; ++i) {
        tail[total_blk - 1u - i] = (uint8_t)((bits >> (i * 8u)) & 0xFFu);
    }
    t18_sha256_block(h, tail);
    if (total_blk == 128u) t18_sha256_block(h, tail + 64u);
    for (unsigned i = 0u; i < 8u; ++i) {
        for (unsigned j = 0u; j < 8u; ++j) {
            out_hex[i * 8u + j] = hex[(h[i] >> ((7u - j) * 4u)) & 0xFu];
        }
    }
    out_hex[64] = '\0';
}

void b04_t18_ref_sha256_hex(const uint8_t *data, size_t len, char out_hex[65])
{
    t18_sha256_hex(data, len, out_hex);
}

static uint64_t t18_fnv64(const uint8_t *p, size_t n)
{
    uint64_t h = 14695981039346656037ull;
    if (!p) return h;
    for (size_t i = 0u; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t t18_fnv64_guest_range(uint32_t va, uint32_t len)
{
    uint64_t h = 14695981039346656037ull;
    if (va == 0u || len == 0u) return 0ull;
    if (b04_range_name(va, len, NULL) == NULL) return 0ull;
    for (uint32_t i = 0u; i < len; ++i) {
        h ^= (uint64_t)b04_read8(va + i);
        h *= 1099511628211ull;
    }
    return h;
}

/* ---- State & tables (all guarded by t18_acquire/t18_release) ---- */
typedef struct {
    uint32_t nss_id;
    uint32_t data_va;
    uint32_t rewritten_size;
    uint32_t raw_size;
    char path[160];
    char raw_sha256[65];
    char rew_sha256[65];
} T18NssRec;

typedef struct {
    int in_use;
    uint64_t token;
    uint64_t t0_us;
    uint32_t ret_va;
    uint32_t obj_id;
    uint32_t arg1_id;
    uint32_t nss_id;
    uint32_t nss_off;
    uint32_t input_len;
    uint64_t obj_before_h;
    uint32_t slist_before;
    char input_sha256[65];
} T18CfgSlot;

static FILE *t18_fp = NULL;
static int t18_inited = 0;
static int t18_finished = 0;
static uint64_t t18_t0_us = 0ull;
static uint32_t t18_seq = 0u;
static uint32_t t18_dropped = 0u;
static uint32_t t18_story_seen = 0u;
static uint32_t t18_cfg_calls = 0u;
static uint32_t t18_eval_calls = 0u;
static uint32_t t18_story_evals = 0u;
static uint32_t t18_glyph_total = 0u;
static uint32_t t18_glyph_dbcs = 0u;
static uint32_t t18_glyph_since_burst = 0u;
static uint32_t t18_glyph_after_input = 0u;
static uint64_t t18_glyph_stream_h = 14695981039346656037ull;
static uint32_t t18_last_frame = 0u;
static uint64_t t18_last_fb_h = 0ull;
static uint32_t t18_present_total = 0u;
static uint32_t t18_present_changed = 0u;
static uint32_t t18_present_after_input = 0u;
static uint32_t t18_input_edges = 0u;
static uint32_t t18_wait_edges = 0u;
static uint32_t t18_milestones_hit = 0u;

static uint32_t t18_obj_vas[T18_MAX_OBJS];
static uint32_t t18_obj_count = 0u;
static T18NssRec t18_nss[T18_MAX_NSS];
static uint32_t t18_nss_count = 0u;
static T18CfgSlot t18_cfg_slots[T18_MAX_CFG_SLOT];
static uint64_t t18_cfg_next_tok = 1ull;

static B04_TLS uint32_t t18_tls_in_eval_idx = 0u;

/* Reuse the exact numeric CP936 3-char keys from t26_route_keys (no prose output). */
static const uint32_t t18_ms_id[12] = {10,20,30,40,41,42,43,44,50,60,70,80};
static const uint16_t t18_ms_keys[12][3] = {
    {0xd5e2, 0xd2bb, 0xc8d5}, {0xd2bb, 0xd7f9, 0xd0a1}, {0xced2, 0xd6aa, 0xb5c0},
    {0xc4c7, 0xc3fc, 0xc1ee}, {0xb2f2, 0xc0c7, 0xd2b0}, {0xcbe4, 0xcede, 0xd3c2},
    {0xc1f9, 0xb2a8, 0xc2de}, {0xbcb8, 0xbaf5, 0xd2aa}, {0xb9ab, 0xb8e6, 0xd4d9},
    {0xb3d0, 0xc3c9, 0xb4f3}, {0xcbfb, 0xd7df, 0xc9cf}, {0xb4e5, 0xc8cb, 0xd3eb}
};
static uint32_t t18_ms_seen[12];
static uint32_t t18_gprev1[64], t18_gprev2[64];

static uint32_t t18_logical_id_locked(uint32_t va)
{
    if (va == 0u) return 0u;
    for (uint32_t i = 0u; i < t18_obj_count; ++i) {
        if (t18_obj_vas[i] == va) return i + 1u;
    }
    if (t18_obj_count < T18_MAX_OBJS) {
        t18_obj_vas[t18_obj_count] = va;
        ++t18_obj_count;
        return t18_obj_count;
    }
    return 0xFFFFu;
}

static uint32_t t18_find_nss_locked(uint32_t va, uint32_t *out_off)
{
    if (out_off) *out_off = 0u;
    if (va == 0u) return 0u;
    /* Search latest-first in case a guest heap VA was recycled across script loads. */
    for (uint32_t k = t18_nss_count; k > 0u; --k) {
        const T18NssRec *r = &t18_nss[k - 1u];
        if (va >= r->data_va && va <= r->data_va + r->rewritten_size) {
            if (out_off) *out_off = va - r->data_va;
            return r->nss_id;
        }
    }
    return 0u;
}

static void t18_sanitize_ascii_id(const char *src, size_t max_in, char *dst, size_t cap)
{
    size_t w = 0u;
    if (cap == 0u) return;
    if (!src) { dst[0] = '\0'; return; }
    for (size_t i = 0u; i < max_in && src[i] != '\0' && w + 1u < cap; ++i) {
        unsigned char c = (unsigned char)src[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '.' ||
            c == '-' || c == '/' || c == ':' || c == '@' || c == '$' || c == '#') {
            dst[w++] = (char)c;
        } else {
            break;
        }
    }
    dst[w] = '\0';
}

/* Extract ONLY a desensitized structural ASCII tag from a tokenized statement.
 * Never copies quoted strings, dialogue bytes, or non-ASCII characters. */
static void t18_extract_stmt_tag(const uint8_t *buf, uint32_t len,
                                 char *tag_out, size_t tag_cap,
                                 int *out_has_non_ascii, int *out_has_quote)
{
    uint32_t i = 0u;
    int non_ascii = 0, has_q = 0;
    for (uint32_t k = 0u; k < len; ++k) {
        if (buf[k] >= 0x80u) non_ascii = 1;
        if (buf[k] == '"' || buf[k] == '\'') has_q = 1;
    }
    if (out_has_non_ascii) *out_has_non_ascii = non_ascii;
    if (out_has_quote) *out_has_quote = has_q;

    while (i < len && (buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\r' || buf[i] == '\n')) ++i;
    if (i >= len) {
        snprintf(tag_out, tag_cap, "EMPTY");
        return;
    }
    if (buf[i] == '<') {
        /* e.g. <PRE box00> or [text0010] - keep only safe ASCII tag up to space/> */
        size_t w = 0u;
        if (w + 1u < tag_cap) tag_out[w++] = 'L';
        if (w + 1u < tag_cap) tag_out[w++] = 'T';
        if (w + 1u < tag_cap) tag_out[w++] = '_';
        ++i;
        while (i < len && w + 1u < tag_cap) {
            uint8_t c = buf[i++];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '_') {
                tag_out[w++] = (char)c;
            } else {
                break;
            }
        }
        tag_out[w] = '\0';
        return;
    }
    if (buf[i] == '[') {
        size_t w = 0u;
        if (w + 1u < tag_cap) tag_out[w++] = 'B';
        if (w + 1u < tag_cap) tag_out[w++] = 'R';
        if (w + 1u < tag_cap) tag_out[w++] = '_';
        ++i;
        while (i < len && w + 1u < tag_cap) {
            uint8_t c = buf[i++];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '_') {
                tag_out[w++] = (char)c;
            } else {
                break;
            }
        }
        tag_out[w] = '\0';
        return;
    }
    size_t w = 0u;
    while (i < len && w + 1u < tag_cap) {
        uint8_t c = buf[i++];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '$' || c == '@' || c == '#') {
            tag_out[w++] = (char)c;
        } else {
            break;
        }
    }
    if (w == 0u) {
        snprintf(tag_out, tag_cap, non_ascii ? "NON_ASCII" : "PUNCT_%02X", (unsigned)buf[i < len ? i : 0u]);
    } else {
        tag_out[w] = '\0';
    }
}

static void t18_emit_locked(const char *json_body)
{
    if (!t18_fp || t18_finished) return;
    if (t18_seq >= T18_MAX_EVENTS) {
        ++t18_dropped;
        return;
    }
    uint32_t s = ++t18_seq;
    uint64_t now = b04_p2_now_us();
    uint64_t rel = (now >= t18_t0_us) ? (now - t18_t0_us) : 0ull;
    fprintf(t18_fp, "{\"seq\":%u,\"t_us\":%llu,\"tid\":%d,%s}\n",
            s, (unsigned long long)rel, b04_thread_id, json_body);
}

void b04_t18_ref_init(void)
{
    if (t18_inited) return;
    t18_acquire();
    if (!t18_inited) {
        const char *out = getenv("B04_T18_REF_OUT");
        t18_inited = 1;
        if (out != NULL && out[0] != '\0') {
            t18_fp = fopen(out, "wb");
            if (t18_fp != NULL) {
                t18_t0_us = b04_p2_now_us();
                b04_t18_ref_on = 1;
                t18_emit_locked("\"kind\":\"header\",\"schema\":\"t18-ref-capture-v1\",\"clock\":\"qpc_us\",\"desensitized\":true,\"max_events\":120000");
                fflush(t18_fp);
                fprintf(stderr, "T18_REF_CAPTURE enabled=1 out=%s\n", out);
                fflush(stderr);
            } else {
                fprintf(stderr, "T18_REF_CAPTURE open_failed=1 out=%s\n", out);
                fflush(stderr);
            }
        }
    }
    t18_release();
}

void b04_t18_ref_note_nss(const char *req_path, const char *resolved,
                          uint32_t data_va, uint32_t rewritten_size,
                          const char *raw_sha256, uint32_t raw_size)
{
    if (!b04_t18_ref_on) return;
    char rew_sha[65];
    const uint8_t *rew_ptr = (data_va != 0u && rewritten_size > 0u) ? b04_mem8_ptr(data_va) : NULL;
    if (rew_ptr) t18_sha256_hex(rew_ptr, rewritten_size, rew_sha);
    else snprintf(rew_sha, sizeof(rew_sha), "0");

    char safe_path[160];
    t18_sanitize_ascii_id(resolved && resolved[0] ? resolved : (req_path ? req_path : ""), 159u, safe_path, sizeof(safe_path));
    int is_story = (strstr(safe_path, "ma00_000") != NULL) ? 1 : 0;

    t18_acquire();
    uint32_t nid = 0u;
    if (t18_nss_count < T18_MAX_NSS) {
        T18NssRec *r = &t18_nss[t18_nss_count++];
        nid = t18_nss_count;
        r->nss_id = nid;
        r->data_va = data_va;
        r->rewritten_size = rewritten_size;
        r->raw_size = raw_size;
        snprintf(r->path, sizeof(r->path), "%s", safe_path);
        snprintf(r->raw_sha256, sizeof(r->raw_sha256), "%s", raw_sha256 ? raw_sha256 : "");
        snprintf(r->rew_sha256, sizeof(r->rew_sha256), "%s", rew_sha);
    }
    if (is_story) t18_story_seen = 1u;
    uint32_t obj_id = t18_logical_id_locked(data_va);
    char buf[512];
    snprintf(buf, sizeof(buf),
             "\"kind\":\"nss_load\",\"nss_id\":%u,\"path\":\"%s\",\"story\":%d,"
             "\"raw_size\":%u,\"raw_sha256\":\"%s\",\"rew_size\":%u,\"rew_sha256\":\"%s\",\"buf_obj\":%u",
             nid, safe_path, is_story, raw_size, raw_sha256 ? raw_sha256 : "",
             rewritten_size, rew_sha, obj_id);
    t18_emit_locked(buf);
    if (is_story && t18_fp) fflush(t18_fp);
    t18_release();
}

void b04_t18_ref_cfg_enter(uint32_t ret_va, uint32_t arg0_va, uint32_t arg1_va,
                           uint32_t arg2_va, uint64_t *out_token)
{
    if (out_token) *out_token = 0ull;
    if (!b04_t18_ref_on) return;

    /* Compute NUL-terminated input length & SHA-256 safely without modifying memory. */
    uint32_t len = 0u;
    char sha[65];
    snprintf(sha, sizeof(sha), "empty");
    if (arg2_va != 0u) {
        uint32_t avail = b04_blit_src_avail(arg2_va);
        if (avail > 0u) {
            const uint8_t *p = b04_mem8_ptr(arg2_va);
            uint32_t cap = avail < (2u * 1024u * 1024u) ? avail : (2u * 1024u * 1024u);
            while (len < cap && p[len] != 0u) ++len;
            t18_sha256_hex(p, len, sha);
        }
    }
    uint64_t obj_before = t18_fnv64_guest_range(arg0_va, 64u);
    uint32_t slist_before = b04_atomic_load_acq_u32(&b04_t15_slist_gen);
    uint64_t now = b04_p2_now_us();

    t18_acquire();
    ++t18_cfg_calls;
    uint32_t obj_id = t18_logical_id_locked(arg0_va);
    uint32_t arg1_id = t18_logical_id_locked(arg1_va);
    uint32_t nss_off = 0u;
    uint32_t nss_id = t18_find_nss_locked(arg2_va, &nss_off);
    uint64_t tok = t18_cfg_next_tok++;
    for (unsigned i = 0u; i < T18_MAX_CFG_SLOT; ++i) {
        if (!t18_cfg_slots[i].in_use) {
            t18_cfg_slots[i].in_use = 1;
            t18_cfg_slots[i].token = tok;
            t18_cfg_slots[i].t0_us = now;
            t18_cfg_slots[i].ret_va = ret_va;
            t18_cfg_slots[i].obj_id = obj_id;
            t18_cfg_slots[i].arg1_id = arg1_id;
            t18_cfg_slots[i].nss_id = nss_id;
            t18_cfg_slots[i].nss_off = nss_off;
            t18_cfg_slots[i].input_len = len;
            t18_cfg_slots[i].obj_before_h = obj_before;
            t18_cfg_slots[i].slist_before = slist_before;
            snprintf(t18_cfg_slots[i].input_sha256, sizeof(t18_cfg_slots[i].input_sha256), "%s", sha);
            if (out_token) *out_token = tok;
            break;
        }
    }
    char buf[512];
    snprintf(buf, sizeof(buf),
             "\"kind\":\"cfg_473280_enter\",\"call\":%u,\"caller\":\"0x%08x\","
             "\"obj_id\":%u,\"arg1_id\":%u,\"nss_id\":%u,\"nss_off\":%u,"
             "\"input_len\":%u,\"input_sha256\":\"%s\","
             "\"obj_before\":\"%016llx\",\"slist_before\":%u",
             t18_cfg_calls, ret_va, obj_id, arg1_id, nss_id, nss_off,
             len, sha, (unsigned long long)obj_before, slist_before);
    t18_emit_locked(buf);
    t18_release();
}

void b04_t18_ref_cfg_leave(uint64_t token, uint32_t arg0_va)
{
    if (!b04_t18_ref_on || token == 0ull) return;
    uint64_t obj_after = t18_fnv64_guest_range(arg0_va, 64u);
    uint32_t slist_after = b04_atomic_load_acq_u32(&b04_t15_slist_gen);
    uint64_t now = b04_p2_now_us();

    t18_acquire();
    for (unsigned i = 0u; i < T18_MAX_CFG_SLOT; ++i) {
        if (t18_cfg_slots[i].in_use && t18_cfg_slots[i].token == token) {
            T18CfgSlot s = t18_cfg_slots[i];
            t18_cfg_slots[i].in_use = 0;
            uint64_t dt = (now >= s.t0_us) ? (now - s.t0_us) : 0ull;
            uint32_t slist_delta = slist_after - s.slist_before;
            int changed = (obj_after != s.obj_before_h || slist_delta != 0u) ? 1 : 0;
            char buf[512];
            snprintf(buf, sizeof(buf),
                     "\"kind\":\"cfg_473280_leave\",\"caller\":\"0x%08x\","
                     "\"obj_id\":%u,\"nss_id\":%u,\"input_len\":%u,"
                     "\"obj_after\":\"%016llx\",\"slist_delta\":%u,\"changed\":%d,\"elapsed_us\":%llu",
                     s.ret_va, s.obj_id, s.nss_id, s.input_len,
                     (unsigned long long)obj_after, slist_delta, changed,
                     (unsigned long long)dt);
            t18_emit_locked(buf);
            break;
        }
    }
    t18_release();
}

uint32_t b04_t18_ref_eval_enter(uint32_t ctx_va, uint32_t cursor_before,
                                uint32_t cursor_after, uint32_t buf_va,
                                uint32_t stmt_len, uint64_t *out_t0)
{
    if (out_t0) *out_t0 = 0ull;
    if (!b04_t18_ref_on) return 0u;
    uint64_t now = b04_p2_now_us();
    if (out_t0) *out_t0 = now;

    uint32_t ctx_kind = (ctx_va != 0u && b04_range_name(ctx_va + 0x1Cu, 4u, NULL)) ? b04_read32(ctx_va + 0x1Cu) : 0u;
    char ctx_name_raw[64];
    char ctx_name_safe[36];
    memset(ctx_name_raw, 0, sizeof(ctx_name_raw));
    if (ctx_va != 0u && b04_range_name(ctx_va + 0x2Cu, 32u, NULL)) {
        for (unsigned i = 0u; i < 63u; ++i) {
            uint8_t c = b04_read8(ctx_va + 0x2Cu + i);
            ctx_name_raw[i] = (char)c;
            if (c == 0u) break;
        }
    }
    t18_sanitize_ascii_id(ctx_name_raw, 63u, ctx_name_safe, sizeof(ctx_name_safe));
    uint64_t ctx_name_h = t18_fnv64((const uint8_t *)ctx_name_raw, strlen(ctx_name_raw));

    uint8_t sample[256];
    uint32_t slen = stmt_len < 256u ? stmt_len : 256u;
    uint64_t stmt_h = 14695981039346656037ull;
    if (buf_va != 0u && stmt_len > 0u) {
        uint32_t avail = b04_blit_src_avail(buf_va);
        uint32_t n = stmt_len < avail ? stmt_len : avail;
        const uint8_t *bp = (n > 0u) ? b04_mem8_ptr(buf_va) : NULL;
        if (bp) {
            stmt_h = t18_fnv64(bp, n);
            if (slen > n) slen = n;
            memcpy(sample, bp, slen);
        } else {
            slen = 0u;
        }
    } else {
        slen = 0u;
    }
    char tag[36];
    int has_non_ascii = 0, has_quote = 0;
    t18_extract_stmt_tag(sample, slen, tag, sizeof(tag), &has_non_ascii, &has_quote);

    t18_acquire();
    uint32_t idx = ++t18_eval_calls;
    int story = (int)t18_story_seen;
    if (story) ++t18_story_evals;
    uint32_t ctx_id = t18_logical_id_locked(ctx_va);
    uint32_t off_before = 0u, off_after = 0u;
    uint32_t nss_id = t18_find_nss_locked(cursor_before, &off_before);
    (void)t18_find_nss_locked(cursor_after, &off_after);

    int should_log = 0;
    if (story && t18_story_evals <= 20000u) should_log = 1;
    else if (!story && (idx <= 300u || (idx % 200u) == 0u)) should_log = 1;

    if (should_log) {
        char buf[512];
        snprintf(buf, sizeof(buf),
                 "\"kind\":\"eval_438820_enter\",\"eval\":%u,\"story\":%d,"
                 "\"ctx_id\":%u,\"ctx_kind\":%u,\"ctx_name\":\"%s\",\"ctx_nh\":\"%016llx\","
                 "\"nss_id\":%u,\"off0\":%u,\"off1\":%u,\"len\":%u,"
                 "\"tag\":\"%s\",\"non_ascii\":%d,\"quote\":%d,\"stmt_h\":\"%016llx\","
                 "\"frame\":%u,\"glyphs\":%u",
                 idx, story, ctx_id, ctx_kind, ctx_name_safe,
                 (unsigned long long)ctx_name_h, nss_id, off_before, off_after,
                 stmt_len, tag, has_non_ascii, has_quote, (unsigned long long)stmt_h,
                 t18_last_frame, t18_glyph_total);
        t18_emit_locked(buf);
    }
    t18_release();
    t18_tls_in_eval_idx = idx;
    return idx;
}

void b04_t18_ref_eval_leave(uint32_t eval_idx, uint64_t t0_us, int returned)
{
    t18_tls_in_eval_idx = 0u;
    if (!b04_t18_ref_on || eval_idx == 0u) return;
    uint64_t now = b04_p2_now_us();
    uint64_t dt = (now >= t0_us) ? (now - t0_us) : 0ull;

    t18_acquire();
    /* Always log leave for story evals that took >= 500 us or did not return normally,
     * plus the first 2000 story evals so the entire first-line trace is paired 1:1. */
    if ((t18_story_seen && (t18_story_evals <= 2000u || dt >= 500ull || !returned)) ||
        (!t18_story_seen && (eval_idx <= 300u || dt >= 5000ull))) {
        char buf[256];
        snprintf(buf, sizeof(buf),
                 "\"kind\":\"eval_438820_leave\",\"eval\":%u,\"ret\":%d,"
                 "\"elapsed_us\":%llu,\"frame\":%u,\"glyphs\":%u",
                 eval_idx, returned, (unsigned long long)dt,
                 t18_last_frame, t18_glyph_total);
        t18_emit_locked(buf);
    }
    t18_release();
}

void b04_t18_ref_glyph(uint32_t ch, uint32_t format, uint32_t tid, uint32_t pc)
{
    if (!b04_t18_ref_on) return;
    t18_acquire();
    ++t18_glyph_total;
    if (ch >= 0x8100u) ++t18_glyph_dbcs;
    t18_glyph_stream_h ^= ((uint64_t)(ch & 0xFFFFu) << 8) | (uint64_t)(format & 0xFFu);
    t18_glyph_stream_h *= 1099511628211ull;

    if (t18_story_seen && tid < 64u && ch >= 0xb000u && ch <= 0xfeffu) {
        if (t18_gprev1[tid] != ch) {
            for (unsigned k = 0u; k < 12u; ++k) {
                if (!t18_ms_seen[k] &&
                    ch == t18_ms_keys[k][2] &&
                    t18_gprev1[tid] == t18_ms_keys[k][1] &&
                    t18_gprev2[tid] == t18_ms_keys[k][0]) {
                    t18_ms_seen[k] = 1u;
                    ++t18_milestones_hit;
                    char buf[320];
                    snprintf(buf, sizeof(buf),
                             "\"kind\":\"text_milestone\",\"text_id\":%u,\"pc\":\"0x%08x\","
                             "\"glyphs\":%u,\"dbcs\":%u,\"glyph_h\":\"%016llx\","
                             "\"eval\":%u,\"in_eval\":%u,\"frame\":%u,\"fb_h\":\"%016llx\"",
                             t18_ms_id[k], pc, t18_glyph_total, t18_glyph_dbcs,
                             (unsigned long long)t18_glyph_stream_h,
                             t18_eval_calls, t18_tls_in_eval_idx,
                             t18_last_frame, (unsigned long long)t18_last_fb_h);
                    t18_emit_locked(buf);
                    if (t18_fp) fflush(t18_fp);
                }
            }
            t18_gprev2[tid] = t18_gprev1[tid];
            t18_gprev1[tid] = ch;
        }
    }

    ++t18_glyph_since_burst;
    int emit = 0;
    if (t18_story_seen) {
        if (t18_glyph_total == 1u || t18_glyph_after_input > 0u || t18_glyph_since_burst >= 16u) {
            emit = 1;
            if (t18_glyph_after_input > 0u) --t18_glyph_after_input;
        }
    } else if (t18_glyph_total == 1u || t18_glyph_since_burst >= 64u) {
        emit = 1;
    }
    if (emit) {
        t18_glyph_since_burst = 0u;
        char buf[320];
        snprintf(buf, sizeof(buf),
                 "\"kind\":\"glyph_burst\",\"story\":%u,\"pc\":\"0x%08x\",\"fmt\":%u,"
                 "\"glyphs\":%u,\"dbcs\":%u,\"glyph_h\":\"%016llx\","
                 "\"eval\":%u,\"in_eval\":%u,\"frame\":%u",
                 t18_story_seen, pc, format, t18_glyph_total, t18_glyph_dbcs,
                 (unsigned long long)t18_glyph_stream_h, t18_eval_calls,
                 t18_tls_in_eval_idx, t18_last_frame);
        t18_emit_locked(buf);
    }
    t18_release();
}

void b04_t18_ref_present(const uint8_t *bgra, uint32_t width, uint32_t height,
                         uint32_t pitch, uint32_t frame_index)
{
    if (!b04_t18_ref_on || !bgra || width == 0u || height == 0u) return;
    /* Fast deterministic 64-bit hash across the full 1024x576 BGRA canvas. */
    uint64_t h = 14695981039346656037ull;
    uint32_t row_qwords = (width * 4u) / 8u;
    for (uint32_t y = 0u; y < height; ++y) {
        const uint8_t *row = bgra + (size_t)y * (size_t)pitch;
        for (uint32_t q = 0u; q < row_qwords; ++q) {
            uint64_t v;
            memcpy(&v, row + (size_t)q * 8u, 8u);
            h ^= v;
            h *= 1099511628211ull;
        }
    }

    t18_acquire();
    ++t18_present_total;
    int changed = (h != t18_last_fb_h) ? 1 : 0;
    if (changed) ++t18_present_changed;
    t18_last_fb_h = h;
    t18_last_frame = frame_index;
    int emit = 0;
    if (changed || frame_index <= 5u || t18_present_after_input > 0u || (frame_index % 60u) == 0u) {
        emit = 1;
        if (t18_present_after_input > 0u) --t18_present_after_input;
    }
    if (emit) {
        char buf[320];
        snprintf(buf, sizeof(buf),
                 "\"kind\":\"present_frame\",\"frame\":%u,\"w\":%u,\"h\":%u,"
                 "\"fb_h\":\"%016llx\",\"changed\":%d,\"story\":%u,"
                 "\"eval\":%u,\"glyphs\":%u,\"glyph_h\":\"%016llx\"",
                 frame_index, width, height, (unsigned long long)h, changed,
                 t18_story_seen, t18_eval_calls, t18_glyph_total,
                 (unsigned long long)t18_glyph_stream_h);
        t18_emit_locked(buf);
    }
    t18_release();
}

void b04_t18_ref_input(const char *dev, uint32_t code, int down, int32_t x, int32_t y)
{
    if (!b04_t18_ref_on) return;
    t18_acquire();
    ++t18_input_edges;
    t18_present_after_input = 4u;
    t18_glyph_after_input = 2u;
    char buf[320];
    snprintf(buf, sizeof(buf),
             "\"kind\":\"input_edge\",\"dev\":\"%s\",\"code\":%u,\"down\":%d,"
             "\"x\":%d,\"y\":%d,\"story\":%u,\"frame\":%u,"
             "\"eval\":%u,\"glyphs\":%u,\"fb_h\":\"%016llx\"",
             dev ? dev : "unk", code, down ? 1 : 0, (int)x, (int)y,
             t18_story_seen, t18_last_frame, t18_eval_calls, t18_glyph_total,
             (unsigned long long)t18_last_fb_h);
    t18_emit_locked(buf);
    if (t18_fp) fflush(t18_fp);
    t18_release();
}

void b04_t18_ref_wait(int is_wmo, uint32_t pc, uint32_t caller,
                      uint32_t obj_token, uint32_t req_ms,
                      uint32_t ret, uint64_t elapsed_us)
{
    if (!b04_t18_ref_on) return;
    uint32_t in_eval = t18_tls_in_eval_idx;
    if (!t18_story_seen && elapsed_us < 10000ull) return;
    if (t18_story_seen && in_eval == 0u && elapsed_us < 5000ull) return;

    t18_acquire();
    ++t18_wait_edges;
    if (t18_wait_edges <= 4000u || in_eval != 0u || elapsed_us >= 20000ull) {
        uint32_t wobj = t18_logical_id_locked(obj_token);
        char buf[320];
        snprintf(buf, sizeof(buf),
                 "\"kind\":\"wait_edge\",\"wmo\":%d,\"pc\":\"0x%08x\",\"caller\":\"0x%08x\","
                 "\"wait_obj\":%u,\"req_ms\":%u,\"ret\":\"0x%x\",\"elapsed_us\":%llu,"
                 "\"story\":%u,\"in_eval\":%u,\"eval\":%u,\"glyphs\":%u,\"frame\":%u",
                 is_wmo ? 1 : 0, pc, caller, wobj, req_ms, ret,
                 (unsigned long long)elapsed_us, t18_story_seen, in_eval,
                 t18_eval_calls, t18_glyph_total, t18_last_frame);
        t18_emit_locked(buf);
    }
    t18_release();
}

void b04_t18_ref_finish(void)
{
    if (!b04_t18_ref_on) return;
    t18_acquire();
    if (!t18_finished && t18_fp != NULL) {
        char buf[512];
        snprintf(buf, sizeof(buf),
                 "\"kind\":\"summary\",\"nss_loads\":%u,\"cfg_calls\":%u,"
                 "\"eval_calls\":%u,\"story_evals\":%u,\"glyphs\":%u,\"dbcs\":%u,"
                 "\"glyph_h\":\"%016llx\",\"presents\":%u,\"present_changed\":%u,"
                 "\"last_fb_h\":\"%016llx\",\"input_edges\":%u,\"wait_edges\":%u,"
                 "\"milestones\":%u,\"logical_objs\":%u,\"dropped\":%u",
                 t18_nss_count, t18_cfg_calls, t18_eval_calls, t18_story_evals,
                 t18_glyph_total, t18_glyph_dbcs, (unsigned long long)t18_glyph_stream_h,
                 t18_present_total, t18_present_changed, (unsigned long long)t18_last_fb_h,
                 t18_input_edges, t18_wait_edges, t18_milestones_hit,
                 t18_obj_count, t18_dropped);
        /* Bypass T18_MAX_EVENTS cap for the final summary line. */
        uint32_t s = ++t18_seq;
        uint64_t now = b04_p2_now_us();
        uint64_t rel = (now >= t18_t0_us) ? (now - t18_t0_us) : 0ull;
        fprintf(t18_fp, "{\"seq\":%u,\"t_us\":%llu,\"tid\":%d,%s}\n",
                s, (unsigned long long)rel, b04_thread_id, buf);
        fflush(t18_fp);
        fclose(t18_fp);
        t18_fp = NULL;
        t18_finished = 1;
        fprintf(stderr, "T18_REF_SUMMARY nss=%u cfg=%u eval=%u story_eval=%u glyphs=%u presents=%u changed=%u inputs=%u waits=%u milestones=%u dropped=%u\n",
                t18_nss_count, t18_cfg_calls, t18_eval_calls, t18_story_evals,
                t18_glyph_total, t18_present_total, t18_present_changed,
                t18_input_edges, t18_wait_edges, t18_milestones_hit, t18_dropped);
        fflush(stderr);
    }
    t18_release();
}

#endif /* B04_T18_REF_CAPTURE_INC */
