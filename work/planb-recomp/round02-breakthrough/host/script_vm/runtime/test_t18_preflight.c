/*
 * test_t18_preflight.c - Ticket 18 preflight gate and 7-class exception
 * matrix (pure C11, deterministic, no game data or clock/network access).
 */
#include "t18_preflight.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_LIVE_A 67u
#define TEST_LIVE_LARGE 180000u
#define TEST_LIVE_CAP (TEST_LIVE_LARGE + 64u)

static unsigned g_checks;

static uint8_t g_live_a[512];
static uint8_t g_live_b[512];
static uint8_t g_live_large[TEST_LIVE_CAP];
static uint8_t g_pack_a[1024];
static uint8_t g_pack_b[1024];
static uint8_t g_pack_large[1024];
static uint8_t g_pack_min[1024];
static uint8_t g_pack_tmp[1024];

static void check(int cond, const char *msg)
{
    ++g_checks;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        exit(1);
    }
}

static void check_status(T18PreflightStatus actual, T18PreflightStatus expected, const char *msg)
{
    ++g_checks;
    if (actual != expected) {
        fprintf(stderr, "FAIL: %s expected=%s actual=%s\n", msg,
                t18_status_name(expected), t18_status_name(actual));
        exit(1);
    }
}

static void check_pack_error(enum ScriptError actual,
                             enum ScriptError expected, const char *msg)
{
    ++g_checks;
    if (actual != expected) {
        fprintf(stderr, "FAIL: %s expected=%d actual=%d\n", msg,
                (int)expected, (int)actual);
        exit(1);
    }
}

static void put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t get_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void sha_hex(const uint8_t digest[32], char out[65])
{
    static const char hex[] = "0123456789abcdef";
    unsigned i;
    for (i = 0u; i < 32u; ++i) {
        out[i * 2u] = hex[(digest[i] >> 4) & 0xFu];
        out[i * 2u + 1u] = hex[digest[i] & 0xFu];
    }
    out[64] = '\0';
}

static void fill_live(uint8_t *buf, size_t len, uint8_t seed)
{
    size_t i;
    for (i = 0u; i < len; ++i) {
        buf[i] = (uint8_t)('a' + (int)((i + (size_t)seed) % 26u));
    }
}

typedef struct T18Fixture {
    const uint8_t *live;
    size_t live_len;
    uint8_t live_sha[32];
    uint8_t *pack;
    size_t pack_len;
    uint32_t encoding;
    uint32_t rewrite_version;
    uint32_t capabilities;
    uint32_t original_bytes;
    uint32_t converted_bytes;
    T18SegmentOffset segments[8];
    uint32_t segment_count;
} T18Fixture;

static void fixture_build(T18Fixture *f, uint8_t *pack_buf, size_t pack_cap,
                          const uint8_t *live, size_t live_len,
                          const char *show_text, uint32_t rewrite_version,
                          int minimal_rows)
{
    uint32_t count = minimal_rows ? 2u : 5u;
    size_t text_len = strlen(show_text);
    uint32_t str_len = (uint32_t)(text_len + 1u);
    size_t total;
    uint8_t *rows;
    uint32_t i;

    check(live_len >= 32u && live_len <= (size_t)0xFFFFFFFFu,
          "fixture live length in u32 range");
    total = (size_t)SP_HEADER_SIZE +
            (size_t)count * (size_t)SP_ROW_SIZE + (size_t)str_len;
    check(total <= pack_cap, "fixture pack capacity");

    memset(pack_buf, 0, total);
    memcpy(pack_buf, "SP35", 4u);
    put_u32le(pack_buf + 4u, 1u);
    put_u32le(pack_buf + 8u, 1u);
    put_u32le(pack_buf + 12u, 936u);
    put_u32le(pack_buf + 16u, rewrite_version);
    put_u32le(pack_buf + 20u,
              minimal_rows ? (uint32_t)SP_TEXT
                           : (uint32_t)(SP_STATE | SP_TEXT | SP_INPUT));
    put_u32le(pack_buf + 24u, (uint32_t)live_len);
    put_u32le(pack_buf + 28u, (uint32_t)live_len);
    put_u32le(pack_buf + 32u, count);
    put_u32le(pack_buf + 36u, str_len);
    /* Fixture construction writes the pack header; the caller expectation is
     * still independently computed from the live bytes in fixture_build. */
    t18_preflight_sha256(live, live_len, pack_buf + 40u);

    rows = pack_buf + SP_HEADER_SIZE;
    if (minimal_rows) {
        put_u32le(rows + 0u, (uint32_t)SP_SHOW);
        put_u32le(rows + 4u, 0u);
        put_u32le(rows + 8u, 0u);
        put_u32le(rows + 12u, 0u);
        rows += SP_ROW_SIZE;
        put_u32le(rows + 0u, (uint32_t)SP_RETURN);
        put_u32le(rows + 4u, 0u);
        put_u32le(rows + 8u, 4u);
        put_u32le(rows + 12u, 4u);
    } else {
        put_u32le(rows + 0u, (uint32_t)SP_READ);
        put_u32le(rows + 4u, 0u);
        put_u32le(rows + 8u, 0u);
        put_u32le(rows + 12u, 0u);
        rows += SP_ROW_SIZE;
        put_u32le(rows + 0u, (uint32_t)SP_JUMP_FALSE);
        put_u32le(rows + 4u, 64u);
        put_u32le(rows + 8u, 4u);
        put_u32le(rows + 12u, 4u);
        rows += SP_ROW_SIZE;
        put_u32le(rows + 0u, (uint32_t)SP_SHOW);
        put_u32le(rows + 4u, 0u);
        put_u32le(rows + 8u, 8u);
        put_u32le(rows + 12u, 8u);
        rows += SP_ROW_SIZE;
        put_u32le(rows + 0u, (uint32_t)SP_WAIT_INPUT);
        put_u32le(rows + 4u, 0u);
        put_u32le(rows + 8u, 16u);
        put_u32le(rows + 12u, 16u);
        rows += SP_ROW_SIZE;
        put_u32le(rows + 0u, (uint32_t)SP_RETURN);
        put_u32le(rows + 4u, 0u);
        put_u32le(rows + 8u, 24u);
        put_u32le(rows + 12u, 24u);
    }
    memcpy(pack_buf + SP_HEADER_SIZE + (size_t)count * (size_t)SP_ROW_SIZE,
           show_text, text_len + 1u);

    f->live = live;
    f->live_len = live_len;
    t18_preflight_sha256(live, live_len, f->live_sha);
    f->pack = pack_buf;
    f->pack_len = total;
    f->encoding = 936u;
    f->rewrite_version = rewrite_version;
    f->capabilities = minimal_rows
        ? (uint32_t)SP_TEXT
        : (uint32_t)(SP_STATE | SP_TEXT | SP_INPUT);
    f->original_bytes = (uint32_t)live_len;
    f->converted_bytes = (uint32_t)live_len;
    f->segment_count = count;
    rows = pack_buf + SP_HEADER_SIZE;
    for (i = 0u; i < count; ++i) {
        f->segments[i].source_offset =
            get_u32le(rows + (size_t)i * SP_ROW_SIZE + 8u);
        f->segments[i].converted_offset =
            get_u32le(rows + (size_t)i * SP_ROW_SIZE + 12u);
    }
}

static T18PreflightCheck make_check(const T18Fixture *f, T18Seam seam,
                                    uint64_t owner_thread,
                                    const uint8_t *expected_sha)
{
    T18PreflightCheck c;
    memset(&c, 0, sizeof(c));
    c.seam = seam;
    c.owner_thread = owner_thread;
    c.pack_bytes = f->pack;
    c.pack_len = f->pack_len;
    c.live_bytes = f->live;
    c.live_len = f->live_len;
    c.live_sha256 = (expected_sha != NULL) ? expected_sha : f->live_sha;
    c.encoding = f->encoding;
    c.rewrite_version = f->rewrite_version;
    c.capabilities = f->capabilities;
    c.expected_original_bytes = f->original_bytes;
    c.expected_converted_bytes = f->converted_bytes;
    c.segments = f->segments;
    c.segment_count = f->segment_count;
    return c;
}

typedef struct EffectLog {
    uint32_t count;
    uint64_t tx[16];
    uint32_t slot[16];
    uint8_t value[16];
    uint8_t observed[16];
    T18Object *object;
} EffectLog;

static void effect_log_reset(EffectLog *log, T18Object *object)
{
    memset(log, 0, sizeof(*log));
    log->object = object;
}

static void record_effect(void *ctx, uint64_t transaction_id,
                          uint32_t write_index, uint32_t slot,
                          uint8_t value)
{
    EffectLog *log = (EffectLog *)ctx;
    uint32_t index = log->count;
    (void)write_index;
    if (index < 16u) {
        log->tx[index] = transaction_id;
        log->slot[index] = slot;
        log->value[index] = value;
        log->observed[index] = (log->object != NULL && slot < 256u)
                                   ? log->object->instance.slots[slot]
                                   : 0u;
    }
    ++log->count;
}

int main(void)
{
    static const char fips_long[] =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    T18Fixture fa, fb, flarge, fmin;
    uint8_t digest[32];
    char hex[65];

    /* ---- SHA-256 known vectors and status mappings ---- */
    t18_preflight_sha256(NULL, 0u, digest);
    sha_hex(digest, hex);
    check(strcmp(hex,
                 "e3b0c44298fc1c149afbf4c8996fb924"
                 "27ae41e4649b934ca495991b7852b855") == 0,
          "FIPS SHA-256 empty vector");
    t18_preflight_sha256((const uint8_t *)"abc", 3u, digest);
    sha_hex(digest, hex);
    check(strcmp(hex,
                 "ba7816bf8f01cfea414140de5dae2223"
                 "b00361a396177a9cb410ff61f20015ad") == 0,
          "FIPS SHA-256 abc vector");
    t18_preflight_sha256((const uint8_t *)fips_long,
                         sizeof(fips_long) - 1u, digest);
    sha_hex(digest, hex);
    check(strcmp(hex,
                 "248d6a61d20638b8e5c026930c3e6039"
                 "a33ce45964ff2167f6ecedd419db06c1") == 0,
          "FIPS SHA-256 long vector");
    check(t18_status_pack_error(T18_PF_ERR_SOURCE) == SP_SOURCE &&
          t18_status_pack_error(T18_PF_ERR_RULES) == SP_RULES &&
          t18_status_pack_error(T18_PF_ERR_HEADER) == SP_HEADER &&
          t18_status_pack_error(T18_PF_ERR_LENGTH) == SP_LENGTH &&
          t18_status_pack_error(T18_PF_OK) == SP_OK,
          "status to ScriptError mapping");

    fill_live(g_live_a, TEST_LIVE_A, 1u);
    fixture_build(&fa, g_pack_a, sizeof(g_pack_a), g_live_a, TEST_LIVE_A,
                  "T18_FIRST_LINE", 1u, 0);
    fill_live(g_live_b, TEST_LIVE_A, 2u);
    fixture_build(&fb, g_pack_b, sizeof(g_pack_b), g_live_b, TEST_LIVE_A,
                  "T18_FIRST_LINE", 1u, 0);
    fill_live(g_live_large, TEST_LIVE_LARGE, 3u);
    fixture_build(&flarge, g_pack_large, sizeof(g_pack_large), g_live_large,
                  TEST_LIVE_LARGE, "T18_LARGE_LINE", 1u, 0);
    fixture_build(&fmin, g_pack_min, sizeof(g_pack_min), g_live_a, TEST_LIVE_A,
                  "MIN_LINE", 1u, 1);

    /* ---- 1. Generic positive: both seams, arbitrary length, no thread id ---- */
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;

        t18_preflight_init(&gate);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        check_status(t18_preflight_check(&gate, &req, &rpt), T18_PF_OK,
                     "cfg seam positive check");
        check(rpt.status == T18_PF_OK && rpt.pack_error == SP_OK,
              "cfg report ok");
        check(rpt.mounted_now == 1u && gate.mounted == 1u &&
              gate.mount_count == 1u && gate.package != NULL,
              "cfg mounts shared package once");
        check(rpt.row_count == 5u && rpt.segment_rows_matched == 5u,
              "cfg offset table fully matched");
        check(rpt.source_bytes == (uint32_t)TEST_LIVE_A &&
              rpt.converted_bytes == (uint32_t)TEST_LIVE_A,
              "cfg bounds reported");
        check(memcmp(rpt.live_sha256, fa.live_sha, 32u) == 0,
              "cfg live sha reported");
        check(rpt.seam == (uint32_t)T18_SEAM_CFG_473280 &&
              rpt.owner_thread == 3u,
              "cfg seam and thread reported");

        req = make_check(&fa, T18_SEAM_EVAL_438820, 19u, NULL);
        check_status(t18_preflight_check(&gate, &req, &rpt), T18_PF_OK,
                     "eval seam recheck positive");
        check(rpt.mounted_now == 0u && gate.mount_count == 1u &&
              rpt.seam == (uint32_t)T18_SEAM_EVAL_438820 &&
              rpt.owner_thread == 19u,
              "eval seam reuses package on another thread");
        check(gate.check_ok == 2u && gate.check_reject == 0u,
              "positive gate counters");
        t18_preflight_close(&gate);
        check(gate.package == NULL && gate.mounted == 0u,
              "gate close clears mounted package");
    }
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;

        t18_preflight_init(&gate);
        check(flarge.live_len == (size_t)TEST_LIVE_LARGE,
              "large fixture length differs from old fixed constant");
        check(flarge.live_len != (size_t)162096u,
              "large fixture is not 162096");
        req = make_check(&flarge, T18_SEAM_EVAL_438820, 77u, NULL);
        check_status(t18_preflight_check(&gate, &req, &rpt), T18_PF_OK,
                     "large arbitrary length positive");
        check(rpt.row_count == 5u && rpt.segment_rows_matched == 5u &&
              rpt.source_bytes == (uint32_t)TEST_LIVE_LARGE &&
              gate.accepted_original_bytes == (uint32_t)TEST_LIVE_LARGE,
              "large length accepted generically");
        t18_preflight_close(&gate);
    }

    /* ---- 2. Missing pack: clean fallback, zero mount ---- */
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;

        t18_preflight_init(&gate);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        req.pack_bytes = NULL;
        req.pack_len = 0u;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_MISSING_PACK, "missing null pack");
        check_pack_error(rpt.pack_error, SP_ARGUMENT, "missing pack error");
        check(gate.missing_pack == 1u && gate.mount_count == 0u &&
              gate.package == NULL && gate.check_ok == 0u,
              "missing pack clean fallback");
        req.pack_bytes = g_pack_a;
        req.pack_len = 0u;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_MISSING_PACK, "missing zero-length pack");
        check(gate.missing_pack == 2u && gate.package == NULL,
              "zero-length pack no mount");
        t18_preflight_close(&gate);
    }

    /* ---- 3. Same-name source change (SP_SOURCE) ---- */
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;
        uint8_t copied[32];

        t18_preflight_init(&gate);
        /* Reverse-copy the expected id from the pack header: must be rejected
         * because the live buffer is source B, not pack A's source. */
        memcpy(copied, fa.pack + 40u, 32u);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, copied);
        req.live_bytes = fb.live;
        req.live_len = fb.live_len;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_SOURCE, "pack-header copied id rejected");
        check_pack_error(rpt.pack_error, SP_SOURCE,
                         "copied id reports SP_SOURCE");
        check(gate.source_reject == 1u && gate.mount_count == 0u &&
              gate.package == NULL,
              "copied id no mount");

        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, fb.live_sha);
        req.live_bytes = fb.live;
        req.live_len = fb.live_len;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_SOURCE, "same-name changed source rejected");
        check_pack_error(rpt.pack_error, SP_SOURCE,
                         "changed source reports SP_SOURCE");
        check(gate.source_reject == 2u && gate.mount_count == 0u &&
              gate.package == NULL,
              "changed source no mount");
        t18_preflight_close(&gate);
    }
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;

        t18_preflight_init(&gate);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        check_status(t18_preflight_check(&gate, &req, &rpt), T18_PF_OK,
                     "source-change gate initially mounts A");
        req = make_check(&fb, T18_SEAM_EVAL_438820, 3u, NULL);
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_SOURCE, "mounted gate rejects source B pack");
        check_pack_error(rpt.pack_error, SP_SOURCE,
                         "mounted gate source change SP_SOURCE");
        check(gate.mount_count == 1u && gate.mounted == 1u &&
              gate.check_ok == 1u && gate.source_reject == 1u,
              "mounted gate keeps original package");
        t18_preflight_close(&gate);
    }

    /* ---- 4. Version/rules mismatch (SP_RULES) ---- */
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;

        t18_preflight_init(&gate);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        req.rewrite_version = 2u;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_RULES, "conversion version mismatch");
        check_pack_error(rpt.pack_error, SP_RULES,
                         "version mismatch reports SP_RULES");
        check(gate.rules_reject == 1u && gate.mount_count == 0u &&
              gate.package == NULL,
              "version mismatch no mount");
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        req.encoding = 932u;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_RULES, "encoding rules mismatch");
        check_pack_error(rpt.pack_error, SP_RULES,
                         "encoding mismatch reports SP_RULES");
        check(gate.rules_reject == 2u && gate.package == NULL,
              "encoding mismatch no mount");
        t18_preflight_close(&gate);
    }

    /* ---- 5. Truncated / bad header and body (SP_HEADER / SP_LENGTH) ---- */
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;

        t18_preflight_init(&gate);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        req.pack_len = 10u;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_HEADER, "truncated header rejected");
        check_pack_error(rpt.pack_error, SP_HEADER,
                         "truncated header SP_HEADER");
        check(gate.header_reject == 1u && gate.mount_count == 0u &&
              gate.package == NULL,
              "truncated header no mount");

        memcpy(g_pack_tmp, g_pack_a, fa.pack_len);
        memcpy(g_pack_tmp, "BAD!", 4u);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        req.pack_bytes = g_pack_tmp;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_HEADER, "bad magic rejected");
        check_pack_error(rpt.pack_error, SP_HEADER,
                         "bad magic SP_HEADER");
        check(gate.header_reject == 2u && gate.package == NULL,
              "bad magic no mount");

        memcpy(g_pack_tmp, g_pack_a, fa.pack_len);
        put_u32le(g_pack_tmp + 4u, 2u);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        req.pack_bytes = g_pack_tmp;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_VERSION, "format version mismatch rejected");
        check_pack_error(rpt.pack_error, SP_VERSION,
                         "format version SP_VERSION");
        check(gate.package == NULL, "format version no mount");

        memcpy(g_pack_tmp, g_pack_a, fa.pack_len);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        req.pack_bytes = g_pack_tmp;
        req.pack_len = fa.pack_len - 3u;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_LENGTH, "truncated body rejected");
        check_pack_error(rpt.pack_error, SP_LENGTH,
                         "truncated body SP_LENGTH");
        check(gate.length_reject == 1u && gate.mount_count == 0u &&
              gate.package == NULL,
              "truncated body no mount");

        req.pack_len = (size_t)SP_HEADER_SIZE + 10u;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_LENGTH, "partial row table rejected");
        check_pack_error(rpt.pack_error, SP_LENGTH,
                         "partial row table SP_LENGTH");
        check(gate.length_reject == 2u && gate.package == NULL,
              "partial row table no mount");
        t18_preflight_close(&gate);
    }

    /* ---- 6. Independent expected segment offset table comparison ---- */
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;
        T18Fixture bad;

        t18_preflight_init(&gate);
        bad = fa;
        bad.segments[2].converted_offset += 1u;
        req = make_check(&bad, T18_SEAM_CFG_473280, 3u, NULL);
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_SEGMENT_TABLE, "offset table mismatch rejected");
        check_pack_error(rpt.pack_error, SP_POSITION,
                         "offset table mismatch SP_POSITION");
        check(rpt.segment_rows_matched == 2u && gate.segment_reject == 1u &&
              gate.mount_count == 0u && gate.package == NULL,
              "offset table mismatch no mount");

        bad = fa;
        bad.segment_count = 4u;
        req = make_check(&bad, T18_SEAM_CFG_473280, 3u, NULL);
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_SEGMENT_TABLE, "segment row count mismatch");
        check_pack_error(rpt.pack_error, SP_POSITION,
                         "segment count mismatch SP_POSITION");
        check(gate.segment_reject == 2u && gate.package == NULL,
              "segment count mismatch no mount");

        bad = fa;
        bad.original_bytes += 1u;
        req = make_check(&bad, T18_SEAM_CFG_473280, 3u, NULL);
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_LENGTH, "expected bounds mismatch rejected");
        check_pack_error(rpt.pack_error, SP_LENGTH,
                         "expected bounds mismatch SP_LENGTH");
        check(gate.length_reject == 1u && gate.package == NULL,
              "expected bounds mismatch no mount");
        t18_preflight_close(&gate);
    }

    /* ---- 7. Unsupported pack capability / opcode ---- */
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;

        t18_preflight_init(&gate);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        req.capabilities = (uint32_t)(SP_STATE | SP_TEXT);
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_CAPABILITY, "unsupported pack capability");
        check_pack_error(rpt.pack_error, SP_CAPABILITY,
                         "unsupported capability SP_CAPABILITY");
        check(gate.mount_count == 0u && gate.package == NULL,
              "unsupported pack capability no mount");

        memcpy(g_pack_tmp, g_pack_a, fa.pack_len);
        put_u32le(g_pack_tmp + SP_HEADER_SIZE, 99u);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        req.pack_bytes = g_pack_tmp;
        check_status(t18_preflight_check(&gate, &req, &rpt),
                     T18_PF_ERR_OPCODE, "unsupported pack opcode");
        check_pack_error(rpt.pack_error, SP_OPCODE,
                         "unsupported opcode SP_OPCODE");
        check(gate.mount_count == 0u && gate.package == NULL,
              "unsupported pack opcode no mount");
        t18_preflight_close(&gate);
    }

    /* ---- 8. Minimal capability gate: unsupported segment batch rollback ---- */
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;
        T18Object obj;
        T18ObjectConfig cfg;
        T18SegmentWrite writes[2];
        T18SegmentBatch batch;
        T18CommitReport crpt;
        EffectLog log;

        t18_preflight_init(&gate);
        req = make_check(&fmin, T18_SEAM_CFG_473280, 5u, NULL);
        check_status(t18_preflight_check(&gate, &req, &rpt), T18_PF_OK,
                     "minimal pack positive");
        check(fmin.capabilities == (uint32_t)SP_TEXT &&
              gate.accepted_capabilities == (uint32_t)SP_TEXT,
              "minimal capabilities recorded");

        t18_object_init(&obj);
        memset(&cfg, 0, sizeof(cfg));
        cfg.instance_id = 601u;
        cfg.generation = 1u;
        cfg.target = 6001u;
        cfg.owner_thread = 5u;
        cfg.visible_flag = 0u;
        check_status(t18_preflight_bind(&gate, &obj, &cfg), T18_PF_OK,
                     "minimal object bind");
        obj.instance.slots[1] = 10u;
        obj.instance.slots[2] = 20u;
        effect_log_reset(&log, &obj);

        memset(writes, 0, sizeof(writes));
        writes[0].segment_index = 0u;
        writes[0].slot = 1u;
        writes[0].capability = (uint32_t)SP_TEXT;
        writes[0].value = 11u;
        writes[1].segment_index = 1u;
        writes[1].slot = 2u;
        writes[1].capability = (uint32_t)SP_STATE;
        writes[1].value = 22u;
        memset(&batch, 0, sizeof(batch));
        batch.transaction_id = 7001u;
        batch.writes = writes;
        batch.write_count = 2u;
        batch.effect = record_effect;
        batch.effect_ctx = &log;

        check_status(t18_object_commit(&obj, 5u, &batch, &crpt),
                     T18_PF_ERR_UNSUPPORTED_SEGMENT,
                     "unsupported capability segment rejected");
        check(crpt.failed_index == 1u && crpt.committed_writes == 0u &&
              crpt.revision == 0u,
              "unsupported capability report");
        check(obj.instance.slots[1] == 10u && obj.instance.slots[2] == 20u &&
              obj.revision == 0u && obj.commit_count == 0u && log.count == 0u,
              "unsupported capability zero side effects");

        writes[1].capability = (uint32_t)SP_TEXT;
        writes[1].segment_index = 2u;
        batch.transaction_id = 7002u;
        check_status(t18_object_commit(&obj, 5u, &batch, &crpt),
                     T18_PF_ERR_UNSUPPORTED_SEGMENT,
                     "segment index out of accepted table rejected");
        check(crpt.failed_index == 1u && obj.instance.slots[1] == 10u &&
              obj.instance.slots[2] == 20u && obj.revision == 0u &&
              obj.commit_count == 0u && log.count == 0u,
              "out-of-range segment zero side effects");

        writes[1].segment_index = 1u;
        batch.transaction_id = 7003u;
        check_status(t18_object_commit(&obj, 5u, &batch, &crpt), T18_PF_OK,
                     "valid minimal batch after rollback");
        check(obj.instance.slots[1] == 11u && obj.instance.slots[2] == 22u &&
              obj.revision == 1u && obj.commit_count == 1u && log.count == 2u,
              "valid minimal batch committed");
        t18_object_close(&obj);
        t18_preflight_close(&gate);
    }

    /* ---- 9. Second independent object shares package, isolates state ---- */
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;
        T18Object obj1, obj2, obj3;
        T18ObjectConfig cfg;
        T18SegmentWrite writes[1];
        T18SegmentBatch batch;
        T18CommitReport crpt;
        EffectLog log;
        const ScriptView *v1;
        const ScriptView *v2;

        t18_preflight_init(&gate);
        req = make_check(&fa, T18_SEAM_CFG_473280, 3u, NULL);
        check_status(t18_preflight_check(&gate, &req, &rpt), T18_PF_OK,
                     "dual object gate mount");

        t18_object_init(&obj1);
        t18_object_init(&obj2);
        t18_object_init(&obj3);
        memset(&cfg, 0, sizeof(cfg));
        cfg.instance_id = 101u;
        cfg.generation = 1u;
        cfg.target = 1001u;
        cfg.owner_thread = 7u;
        cfg.visible_flag = 0u;
        check_status(t18_preflight_bind(&gate, &obj1, &cfg), T18_PF_OK,
                     "bind object 1");
        check(obj1.bound == 1u && obj1.instance.package == gate.package &&
              obj1.instance.id == 101u && obj1.instance.generation == 1u &&
              obj1.instance.target == 1001u && obj1.owner_thread == 7u,
              "object 1 identity");
        check(obj1.instance.pc == 0u && obj1.instance.slots[0] == 0u &&
              obj1.instance.slots[1] == 0u,
              "object 1 visible=0 not preset to 1");

        cfg.instance_id = 202u;
        cfg.target = 2002u;
        cfg.owner_thread = 3u;
        check_status(t18_preflight_bind(&gate, &obj2, &cfg), T18_PF_OK,
                     "bind object 2");
        cfg.instance_id = 303u;
        cfg.generation = 2u;
        cfg.target = 3003u;
        cfg.owner_thread = 97u;
        cfg.visible_flag = 1u;
        check_status(t18_preflight_bind(&gate, &obj3, &cfg), T18_PF_OK,
                     "bind object 3");
        check(obj1.instance.package == obj2.instance.package &&
              obj2.instance.package == obj3.instance.package,
              "objects share one immutable package pointer");
        check(obj2.instance.slots[0] == 0u && obj3.instance.slots[0] == 1u &&
              obj1.owner_thread == 7u && obj2.owner_thread == 3u &&
              obj3.owner_thread == 97u,
              "visible flag caller-controlled and threads arbitrary");
        v1 = script_view(&obj1.instance);
        v2 = script_view(&obj2.instance);
        check(v1 != NULL && v1 == v2 && v1->count == 5u &&
              v1->original_bytes == (uint32_t)TEST_LIVE_A,
              "shared read-only view");

        obj1.instance.slots[3] = 0xABu;
        obj1.instance.pc = 2u;
        check(obj2.instance.slots[3] == 0u && obj2.instance.pc == 0u &&
              obj3.instance.slots[3] == 0u && obj3.instance.pc == 0u,
              "instance mutable state isolated");

        memset(writes, 0, sizeof(writes));
        writes[0].segment_index = 0u;
        writes[0].slot = 5u;
        writes[0].capability = (uint32_t)SP_STATE;
        writes[0].value = 0x55u;
        memset(&batch, 0, sizeof(batch));
        batch.transaction_id = 1001u;
        batch.writes = writes;
        batch.write_count = 1u;
        batch.effect = record_effect;
        batch.effect_ctx = &log;
        effect_log_reset(&log, &obj1);
        check_status(t18_object_commit(&obj1, 7u, &batch, &crpt), T18_PF_OK,
                     "object 1 commit thread 7");
        check(obj1.instance.slots[5] == 0x55u &&
              obj2.instance.slots[5] == 0u && obj3.instance.slots[5] == 0u,
              "object 1 commit isolated");
        writes[0].value = 0x66u;
        batch.transaction_id = 2002u;
        effect_log_reset(&log, &obj2);
        check_status(t18_object_commit(&obj2, 3u, &batch, &crpt), T18_PF_OK,
                     "object 2 commit thread 3");
        check(obj1.instance.slots[5] == 0x55u &&
              obj2.instance.slots[5] == 0x66u && obj3.instance.slots[5] == 0u,
              "object 2 commit isolated");
        writes[0].value = 0x77u;
        batch.transaction_id = 3003u;
        effect_log_reset(&log, &obj3);
        check_status(t18_object_commit(&obj3, 97u, &batch, &crpt), T18_PF_OK,
                     "object 3 commit thread 97");
        check(obj1.instance.slots[5] == 0x55u &&
              obj2.instance.slots[5] == 0x66u && obj3.instance.slots[5] == 0x77u,
              "object 3 commit isolated");
        check(v1->count == 5u && v1->original_bytes == (uint32_t)TEST_LIVE_A &&
              get_u32le(v1->rows + 2u * SP_ROW_SIZE + 8u) ==
                  fa.segments[2].source_offset,
              "shared package view unchanged after commits");

        {
            T18PreflightCheck miss = req;
            T18PreflightReport mrpt;
            miss.pack_bytes = NULL;
            miss.pack_len = 0u;
            check_status(t18_preflight_check(&gate, &miss, &mrpt),
                         T18_PF_ERR_MISSING_PACK,
                         "missing pack on mounted gate");
            check(gate.package != NULL && gate.mounted == 1u &&
                  gate.mount_count == 1u && gate.check_ok == 1u &&
                  obj1.instance.slots[5] == 0x55u &&
                  obj2.instance.slots[5] == 0x66u,
                  "missing pack leaves mounted state intact");
        }

        t18_object_close(&obj1);
        check(obj1.bound == 0u && obj1.instance.package == NULL,
              "object 1 close unbinds");
        writes[0].slot = 6u;
        writes[0].value = 0x12u;
        batch.transaction_id = 2003u;
        effect_log_reset(&log, &obj2);
        check_status(t18_object_commit(&obj2, 3u, &batch, &crpt), T18_PF_OK,
                     "object 2 works after object 1 close");
        check(obj2.instance.slots[6] == 0x12u &&
              obj3.instance.slots[6] == 0u,
              "object 2 commit remains isolated");
        t18_object_close(&obj2);
        t18_object_close(&obj3);
        t18_preflight_close(&gate);
    }

    /* ---- 10. Rollback before first write; wrong thread; committed no replay ---- */
    {
        T18Preflight gate;
        T18PreflightCheck req;
        T18PreflightReport rpt;
        T18Object obj;
        T18ObjectConfig cfg;
        T18SegmentWrite writes[3];
        T18SegmentBatch batch;
        T18CommitReport crpt;
        EffectLog log;

        t18_preflight_init(&gate);
        req = make_check(&fa, T18_SEAM_EVAL_438820, 123u, NULL);
        check_status(t18_preflight_check(&gate, &req, &rpt), T18_PF_OK,
                     "rollback gate mounts");

        t18_object_init(&obj);
        memset(&cfg, 0, sizeof(cfg));
        cfg.instance_id = 501u;
        cfg.generation = 1u;
        cfg.target = 5001u;
        cfg.owner_thread = 123u;
        cfg.visible_flag = 0u;
        check_status(t18_preflight_bind(&gate, &obj, &cfg), T18_PF_OK,
                     "rollback object bind");
        obj.instance.slots[1] = 10u;
        obj.instance.slots[2] = 20u;
        obj.instance.slots[3] = 30u;
        effect_log_reset(&log, &obj);

        memset(writes, 0, sizeof(writes));
        writes[0].segment_index = 0u;
        writes[0].slot = 1u;
        writes[0].capability = (uint32_t)SP_STATE;
        writes[0].value = 11u;
        writes[1].segment_index = 1u;
        writes[1].slot = 2u;
        writes[1].capability = (uint32_t)SP_STATE;
        writes[1].value = 22u;
        writes[2].segment_index = 5u;
        writes[2].slot = 3u;
        writes[2].capability = (uint32_t)SP_STATE;
        writes[2].value = 33u;
        memset(&batch, 0, sizeof(batch));
        batch.transaction_id = 9001u;
        batch.writes = writes;
        batch.write_count = 3u;
        batch.effect = record_effect;
        batch.effect_ctx = &log;

        check_status(t18_object_commit(&obj, 123u, &batch, &crpt),
                     T18_PF_ERR_UNSUPPORTED_SEGMENT,
                     "full batch unsupported segment rollback");
        check(crpt.failed_index == 2u && crpt.committed_writes == 0u &&
              crpt.revision == 0u && crpt.replay == 0u,
              "unsupported batch report");
        check(obj.instance.slots[1] == 10u &&
              obj.instance.slots[2] == 20u &&
              obj.instance.slots[3] == 30u && obj.revision == 0u &&
              obj.commit_count == 0u && log.count == 0u &&
              gate.commit_count == 0u,
              "unsupported batch zero side effects before first write");

        writes[2].segment_index = 4u;
        batch.transaction_id = 9002u;
        check_status(t18_object_commit(&obj, 124u, &batch, &crpt),
                     T18_PF_ERR_THREAD, "wrong acting thread rejected");
        check(obj.instance.slots[1] == 10u &&
              obj.instance.slots[2] == 20u &&
              obj.instance.slots[3] == 30u && obj.revision == 0u &&
              obj.commit_count == 0u && log.count == 0u &&
              gate.thread_reject == 1u,
              "wrong acting thread zero side effects");

        check_status(t18_object_commit(&obj, 123u, &batch, &crpt), T18_PF_OK,
                     "valid transaction 9002 commits");
        check(crpt.committed_writes == 3u && crpt.revision == 1u &&
              crpt.replay == 0u,
              "valid transaction report");
        check(obj.instance.slots[1] == 11u &&
              obj.instance.slots[2] == 22u &&
              obj.instance.slots[3] == 33u && obj.revision == 1u &&
              obj.commit_count == 1u && obj.committed_ids[0] == 9002u,
              "valid transaction state/ledger");
        check(log.count == 3u && log.tx[0] == 9002u &&
              log.slot[0] == 1u && log.value[0] == 11u &&
              log.observed[0] == 11u && log.tx[2] == 9002u &&
              log.observed[2] == 33u,
              "valid transaction effects exactly once");

        writes[0].value = 99u;
        writes[1].value = 88u;
        writes[2].value = 77u;
        batch.transaction_id = 9002u;
        check_status(t18_object_commit(&obj, 123u, &batch, &crpt),
                     T18_PF_ERR_REPLAY, "committed transaction replay rejected");
        check(crpt.replay == 1u && crpt.committed_writes == 0u &&
              crpt.revision == 1u && gate.replay_reject == 1u,
              "replay report");
        check(obj.instance.slots[1] == 11u &&
              obj.instance.slots[2] == 22u &&
              obj.instance.slots[3] == 33u && obj.revision == 1u &&
              obj.commit_count == 1u && log.count == 3u,
              "replay adds zero effects");

        writes[0].segment_index = 3u;
        writes[0].slot = 4u;
        writes[0].capability = (uint32_t)SP_INPUT;
        writes[0].value = 44u;
        batch.transaction_id = 9003u;
        batch.write_count = 1u;
        check_status(t18_object_commit(&obj, 123u, &batch, &crpt), T18_PF_OK,
                     "later transaction 9003 commits");
        check(obj.instance.slots[4] == 44u && obj.revision == 2u &&
              obj.commit_count == 2u && obj.committed_ids[1] == 9003u &&
              log.count == 4u,
              "later transaction state/ledger");

        writes[0].value = 99u;
        batch.transaction_id = 9002u;
        batch.write_count = 1u;
        check_status(t18_object_commit(&obj, 123u, &batch, &crpt),
                     T18_PF_ERR_REPLAY,
                     "old committed transaction rejected after later commit");
        check(crpt.replay == 1u && obj.instance.slots[4] == 44u &&
              obj.instance.slots[1] == 11u && obj.revision == 2u &&
              obj.commit_count == 2u && log.count == 4u &&
              gate.replay_reject == 2u,
              "old replay adds zero effects after later commit");

        t18_object_close(&obj);
        t18_preflight_close(&gate);
    }

    printf("T18_PREFLIGHT_TEST PASS checks=%u\n", g_checks);
    return 0;
}
