/*
 * test_rewrite_map.c - Win64 MSVC C11 self-test for T42.1.
 *
 * Compile together with rewrite_map.c and the repository root
 * b04_horizontal.c: every conversion fixture is compared byte-for-byte with
 * the runtime rewrite implementation.  No game archive, save or simulator is
 * touched; sources are synthetic ASCII/GBK/Shift-JIS byte strings.
 */
#include "rewrite_map.h"
#include "../../../b04_horizontal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned g_assertions;
static unsigned g_failures;
static unsigned g_cases;
static const char *g_case = "setup";

#define CHECK(cond) \
    do { \
        ++g_assertions; \
        if (!(cond)) { \
            ++g_failures; \
            fprintf(stderr, "FAIL case=%s line=%d expr=%s\n", \
                    g_case, __LINE__, #cond); \
        } \
    } while (0)

static void check_u32_impl(uint32_t actual, uint32_t expected,
                           const char *label, int line)
{
    ++g_assertions;
    if (actual != expected) {
        ++g_failures;
        fprintf(stderr, "FAIL case=%s line=%d %s actual=%lu expected=%lu\n",
                g_case, line, label, (unsigned long)actual,
                (unsigned long)expected);
    }
}

#define CHECK_U32(actual, expected) \
    check_u32_impl((uint32_t)(actual), (uint32_t)(expected), #actual, __LINE__)

/* Provided by b04_probe.c in the real host; the fixture only needs a stub. */
void b04_sw_evidence(const char *text)
{
    (void)text;
}

static void hex_encode(const uint8_t *data, size_t n, char *out)
{
    static const char digits[] = "0123456789abcdef";
    size_t i;

    for (i = 0u; i < n; ++i) {
        out[i * 2u] = digits[data[i] >> 4];
        out[i * 2u + 1u] = digits[data[i] & 0x0Fu];
    }
    out[n * 2u] = '\0';
}

static int contains_bytes(const uint8_t *hay, uint32_t hay_len,
                          const uint8_t *needle, uint32_t needle_len)
{
    uint32_t i;

    if (needle_len == 0u) return 1;
    if (hay_len < needle_len) return 0;
    for (i = 0u; i + needle_len <= hay_len; ++i) {
        if (memcmp(hay + i, needle, needle_len) == 0) return 1;
    }
    return 0;
}

static int sha_matches(const uint8_t hash[REWRITE_SHA256_BYTES],
                       const uint8_t *data, uint32_t len)
{
    uint8_t expected[REWRITE_SHA256_BYTES];

    rewrite_map_sha256(data, len, expected);
    return memcmp(hash, expected, REWRITE_SHA256_BYTES) == 0;
}

static RewriteStatus do_rewrite(const char *path, const uint8_t *data,
                                uint32_t len, uint32_t direction,
                                RewriteResult *result)
{
    RewriteRequest req;

    memset(&req, 0, sizeof(req));
    req.guest_path = path;
    req.source = data;
    req.source_size = len;
    req.direction_flag = direction;
    req.rewrite_rule_version = REWRITE_RULE_VERSION;
    req.input_rewritten_flag = 0u;
    req.expected_source_sha256 = NULL;
    return rewrite_map_rewrite(&req, result);
}

/* Check that rows partition both strings and every byte offset maps by the
 * documented copy/replacement convention. */
static void check_map_consistent(const RewriteResult *res)
{
    uint32_t orig = 0u;
    uint32_t conv = 0u;
    uint32_t i;

    for (i = 0u; i < res->span_count; ++i) {
        const RewriteSpan *s = &res->spans[i];
        uint32_t k;

        CHECK_U32(s->orig_offset, orig);
        CHECK_U32(s->conv_offset, conv);
        CHECK(s->orig_len != 0u);
        CHECK(s->conv_len != 0u);
        if (s->kind == REWRITE_SPAN_COPY) {
            CHECK_U32(s->orig_len, s->conv_len);
            CHECK_U32(s->rule_id, REWRITE_RULE_NONE);
        } else {
            CHECK(s->kind == REWRITE_SPAN_TOKEN ||
                  s->kind == REWRITE_SPAN_STATEMENT);
            CHECK(s->rule_id != REWRITE_RULE_NONE);
            CHECK(s->rule_id < 46u);
        }
        for (k = 0u; k < s->orig_len; ++k) {
            uint32_t mapped = 0u;
            CHECK(rewrite_map_orig_to_conv(res, orig + k, &mapped) == REWRITE_OK);
            if (s->kind == REWRITE_SPAN_COPY) {
                CHECK_U32(mapped, conv + k);
            } else {
                CHECK_U32(mapped, conv);
            }
            CHECK(rewrite_map_span_at_orig(res, orig + k) == s);
        }
        for (k = 0u; k < s->conv_len; ++k) {
            uint32_t mapped = 0u;
            CHECK(rewrite_map_conv_to_orig(res, conv + k, &mapped) == REWRITE_OK);
            if (s->kind == REWRITE_SPAN_COPY) {
                CHECK_U32(mapped, orig + k);
            } else {
                CHECK_U32(mapped, orig);
            }
            CHECK(rewrite_map_span_at_conv(res, conv + k) == s);
        }
        orig += s->orig_len;
        conv += s->conv_len;
    }
    CHECK_U32(orig, res->original_size);
    CHECK_U32(conv, res->byte_count);

    {
        uint32_t mapped = 0u;
        CHECK(rewrite_map_orig_to_conv(res, res->original_size, &mapped) ==
              REWRITE_OK);
        CHECK_U32(mapped, res->byte_count);
        CHECK(rewrite_map_conv_to_orig(res, res->byte_count, &mapped) ==
              REWRITE_OK);
        CHECK_U32(mapped, res->original_size);
        CHECK(rewrite_map_span_at_orig(res, res->original_size) == NULL);
        CHECK(rewrite_map_span_at_conv(res, res->byte_count) == NULL);
        CHECK(rewrite_map_orig_to_conv(res, res->original_size + 1u, &mapped) ==
              REWRITE_ERR_OFFSET);
        CHECK(rewrite_map_conv_to_orig(res, res->byte_count + 1u, &mapped) ==
              REWRITE_ERR_OFFSET);
    }
}

static void compare_runtime(const char *path, const uint8_t *src, uint32_t len)
{
    uint8_t *copy;
    uint8_t *runtime;
    uint32_t runtime_len = len;
    unsigned runtime_changes = 0u;
    RewriteResult res;
    RewriteStatus st;

    copy = (uint8_t *)malloc((size_t)len + 1u);
    CHECK(copy != NULL);
    if (copy == NULL) return;
    if (len != 0u) memcpy(copy, src, len);
    copy[len] = 0u;
    runtime = b04_horizontal_rewrite_script(path, copy, &runtime_len,
                                            &runtime_changes);
    CHECK(runtime != NULL);

    st = do_rewrite(path, src, len, REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        CHECK_U32(res.byte_count, runtime_len);
        CHECK_U32(res.changes, (uint32_t)runtime_changes);
        if (runtime != NULL && res.byte_count == runtime_len && len != 0u) {
            CHECK(memcmp(res.bytes, runtime, runtime_len) == 0);
        }
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }
    free(runtime);
}

static const uint8_t v_noop[] = "plain text 123; FunctionCall(1);\n";
static const uint8_t v_basic[] =
    "TypeBeginCIFO(1); SetTextA(\"abc\"); FwC(1); TypeBeginHI(0);";
static const uint8_t v_colors[] =
    "SetTextEXCColor(\"RED\");SetTextEXCColor(\"#990000\");SetTextAH(1);";
static const uint8_t v_boundary[] =
    "xSetTextA(1) TypeBeginX(1) Fw(1) NwC(1) SetFwC";
static const uint8_t v_growth[] = "SetTextA(\"a\");SetTextA(\"b\");";
static const uint8_t v_multibyte[] = {
    0xB2, 0xE2, 0xCA, 0xD4, 0x20, 0x53, 0x65, 0x74, 0x54, 0x65, 0x78, 0x74,
    0x41, 0x28, 0x31, 0x29, 0x3B, 0x20, 0xC4, 0xE3, 0x20, 0x53, 0x65, 0x74,
    0x54, 0x65, 0x78, 0x74, 0x45, 0x58, 0x43, 0x43, 0x6F, 0x6C, 0x6F, 0x72,
    0x28, 0x22, 0x23, 0x39, 0x39, 0x30, 0x30, 0x30, 0x30, 0x22, 0x29, 0x3B,
    0x20, 0x82, 0xA0, 0x20, 0x46, 0x77, 0x43, 0x28, 0x32, 0x29, 0x3B, 0x20,
    0xE0, 0x40, 0x20, 0x4E, 0x77, 0x4C, 0x28, 0x33, 0x29, 0x3B, 0x20, 0x81,
    0x53, 0x65, 0x74, 0x54, 0x65, 0x78, 0x74, 0x41, 0x28, 0x34, 0x29, 0x3B,
    0x20, 0x81, 0x28, 0x53, 0x65, 0x74, 0x54, 0x65, 0x78, 0x74, 0x41, 0x28,
    0x35, 0x29, 0x3B, 0x20, 0x81
};

static const char *const k_all_from[44] = {
    "TypeBeginCI", "TypeBeginCO", "TypeBeginCIO", "TypeBeginCIFO",
    "TypeBeginRI", "TypeBeginRO", "TypeBeginRIO", "TypeBeginRIFO",
    "TypeBeginLI", "TypeBeginLO", "TypeBeginLIO", "TypeBeginLIFO",
    "TypeBeginTimeCI", "TypeBeginTimeCO", "TypeBeginTimeCIO",
    "TypeBeginTimeCIFO", "TypeBeginTimeRI", "TypeBeginTimeRO",
    "TypeBeginTimeRIO", "TypeBeginTimeRIFO", "TypeBeginTimeLI",
    "TypeBeginTimeLO", "TypeBeginTimeLIO", "TypeBeginTimeLIFO",
    "SetTextEXC", "SetTextEXR", "SetTextEXL", "SetTextEXCH",
    "SetTextEXhyperR", "SetTextA", "TypeBeginNOHIO", "TypeBeginEXIO",
    "SetFwC", "SetFwL", "SetFwR", "SetNwC", "SetNwL", "SetNwR",
    "FwC", "FwL", "FwR", "NwC", "NwL", "NwR"
};

static uint32_t build_all_rules(uint8_t *buf, uint32_t cap)
{
    static const char tail[] =
        " SetTextEXCColor(\"RED\"); SetTextEXCColor(\"#990000\");";
    uint32_t pos = 0u;
    size_t i;

    for (i = 0u; i < 44u; ++i) {
        size_t n = strlen(k_all_from[i]);
        if ((size_t)pos + n + 4u + 2u + (sizeof(tail) - 1u) >= (size_t)cap) {
            return 0u;
        }
        memcpy(buf + pos, k_all_from[i], n);
        pos += (uint32_t)n;
        memcpy(buf + pos, "(1);", 4u);
        pos += 4u;
        if (i != 43u) buf[pos++] = (uint8_t)' ';
    }
    memcpy(buf + pos, tail, sizeof(tail) - 1u);
    pos += (uint32_t)(sizeof(tail) - 1u);
    return pos;
}

static void test_sha256(void)
{
    static const char *const empty_hex =
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    static const char *const abc_hex =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    static const char *const long_hex =
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1";
    static const char *const long_msg =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    uint8_t digest[REWRITE_SHA256_BYTES];
    char hex[65];

    g_case = "sha256_vectors";
    ++g_cases;
    rewrite_map_sha256((const uint8_t *)"", 0u, digest);
    hex_encode(digest, REWRITE_SHA256_BYTES, hex);
    CHECK(strcmp(hex, empty_hex) == 0);
    rewrite_map_sha256(NULL, 0u, digest);
    hex_encode(digest, REWRITE_SHA256_BYTES, hex);
    CHECK(strcmp(hex, empty_hex) == 0);
    rewrite_map_sha256((const uint8_t *)"abc", 3u, digest);
    hex_encode(digest, REWRITE_SHA256_BYTES, hex);
    CHECK(strcmp(hex, abc_hex) == 0);
    rewrite_map_sha256((const uint8_t *)long_msg, strlen(long_msg), digest);
    hex_encode(digest, REWRITE_SHA256_BYTES, hex);
    CHECK(strcmp(hex, long_hex) == 0);
}

static void test_no_conversion(void)
{
    RewriteResult res;
    RewriteStatus st;

    g_case = "no_conversion_input";
    ++g_cases;

    compare_runtime("ma00_noop.nss", v_noop, (uint32_t)(sizeof(v_noop) - 1u));
    st = do_rewrite("ma00_noop.nss", v_noop, (uint32_t)(sizeof(v_noop) - 1u),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        CHECK_U32(res.byte_count, (uint32_t)(sizeof(v_noop) - 1u));
        CHECK_U32(res.original_size, (uint32_t)(sizeof(v_noop) - 1u));
        CHECK_U32(res.changes, 0u);
        CHECK_U32(res.identity.direction_flag, REWRITE_DIRECTION_HORIZONTAL);
        CHECK_U32(res.identity.rewrite_rule_version, REWRITE_RULE_VERSION);
        CHECK_U32(res.identity.rewritten_flag, 0u);
        CHECK(res.bytes != NULL);
        if (res.bytes != NULL) {
            CHECK(memcmp(res.bytes, v_noop, sizeof(v_noop) - 1u) == 0);
            CHECK(res.bytes[res.byte_count] == 0u);
        }
        CHECK(sha_matches(res.identity.source_sha256, v_noop,
                          (uint32_t)(sizeof(v_noop) - 1u)));
        CHECK_U32(res.span_count, 1u);
        if (res.span_count == 1u) {
            CHECK_U32(res.spans[0].kind, REWRITE_SPAN_COPY);
            CHECK_U32(res.spans[0].orig_offset, 0u);
            CHECK_U32(res.spans[0].orig_len, (uint32_t)(sizeof(v_noop) - 1u));
            CHECK_U32(res.spans[0].conv_offset, 0u);
            CHECK_U32(res.spans[0].conv_len, (uint32_t)(sizeof(v_noop) - 1u));
        }
        check_map_consistent(&res);
        rewrite_map_free(&res);
        CHECK(res.bytes == NULL);
        CHECK_U32(res.byte_count, 0u);
        CHECK_U32(res.span_count, 0u);
    }

    /* Path predicate mirrors b04_h_story_script(): case-insensitive on the
     * basename, both slash kinds, only m*.nss members. */
    CHECK(rewrite_map_is_story_script("ma00_000.nss") == 1);
    CHECK(rewrite_map_is_story_script("nss/ma00_000.NSS") == 1);
    CHECK(rewrite_map_is_story_script("nss\\mb12_009.nSs") == 1);
    CHECK(rewrite_map_is_story_script("m.nss") == 1);
    CHECK(rewrite_map_is_story_script("function.nss") == 0);
    CHECK(rewrite_map_is_story_script("cm00.nss") == 0);
    CHECK(rewrite_map_is_story_script("ma00.nss.bak") == 0);
    CHECK(rewrite_map_is_story_script(NULL) == 0);

    compare_runtime("nss/ma00_000.NSS", v_basic,
                    (uint32_t)(sizeof(v_basic) - 1u));
    compare_runtime("nss\\mb12_009.nSs", v_basic,
                    (uint32_t)(sizeof(v_basic) - 1u));
    compare_runtime("function.nss", v_basic,
                    (uint32_t)(sizeof(v_basic) - 1u));
    compare_runtime("cm00.nss", v_basic,
                    (uint32_t)(sizeof(v_basic) - 1u));

    /* Non-story path with rewriteable bytes passes through unchanged + 1:1. */
    st = do_rewrite("function.nss", v_basic,
                    (uint32_t)(sizeof(v_basic) - 1u),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        CHECK_U32(res.changes, 0u);
        CHECK_U32(res.identity.rewritten_flag, 0u);
        CHECK_U32(res.byte_count, (uint32_t)(sizeof(v_basic) - 1u));
        CHECK(memcmp(res.bytes, v_basic, sizeof(v_basic) - 1u) == 0);
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }

    /* Vertical direction is an explicit pass-through, not an empty rewrite. */
    st = do_rewrite("ma00_noop.nss", v_basic,
                    (uint32_t)(sizeof(v_basic) - 1u),
                    REWRITE_DIRECTION_VERTICAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        CHECK_U32(res.changes, 0u);
        CHECK_U32(res.identity.direction_flag, REWRITE_DIRECTION_VERTICAL);
        CHECK_U32(res.identity.rewritten_flag, 0u);
        CHECK_U32(res.byte_count, (uint32_t)(sizeof(v_basic) - 1u));
        CHECK(memcmp(res.bytes, v_basic, sizeof(v_basic) - 1u) == 0);
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }

    /* GBK/Shift-JIS text without tokens: byte-identical + 1:1 copy row. */
    {
        static const uint8_t gbk_noop[] = {
            0xB2, 0xE2, 0xCA, 0xD4, 0x20, 0xC4, 0xE3, 0x20, 0x82, 0xA0
        };
        compare_runtime("ma00_gbk_noop.nss", gbk_noop,
                        (uint32_t)sizeof(gbk_noop));
    }

    /* Empty input has no spans and maps 0 <-> 0. */
    st = do_rewrite("ma00_empty.nss", NULL, 0u,
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        CHECK(res.bytes != NULL);
        CHECK_U32(res.byte_count, 0u);
        CHECK_U32(res.original_size, 0u);
        CHECK_U32(res.changes, 0u);
        CHECK_U32(res.identity.rewritten_flag, 0u);
        CHECK_U32(res.span_count, 0u);
        CHECK(sha_matches(res.identity.source_sha256, NULL, 0u));
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }
}

static void test_normal_rewrite(void)
{
    RewriteResult res;
    RewriteStatus st;
    uint8_t all_buf[2048];
    uint32_t all_len;

    g_case = "normal_rewrite";
    ++g_cases;

    compare_runtime("ma00_basic.nss", v_basic,
                    (uint32_t)(sizeof(v_basic) - 1u));
    compare_runtime("ma00_colors.nss", v_colors,
                    (uint32_t)(sizeof(v_colors) - 1u));
    compare_runtime("ma00_boundary.nss", v_boundary,
                    (uint32_t)(sizeof(v_boundary) - 1u));

    st = do_rewrite("ma00_basic.nss", v_basic,
                    (uint32_t)(sizeof(v_basic) - 1u),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        static const char expected[] =
            "TypeBeginHIFO(1); SetTextAH(\"abc\"); FwH(1); TypeBeginHI(0);";
        const char *needle = strstr((const char *)v_basic, "SetTextA(");
        uint32_t pos = needle != NULL ?
            (uint32_t)(needle - (const char *)v_basic) : 0u;
        const RewriteSpan *span;

        CHECK_U32(res.byte_count, (uint32_t)(sizeof(expected) - 1u));
        CHECK_U32(res.changes, 3u);
        CHECK_U32(res.identity.rewritten_flag, 1u);
        CHECK_U32(res.identity.direction_flag, REWRITE_DIRECTION_HORIZONTAL);
        CHECK_U32(res.identity.rewrite_rule_version, REWRITE_RULE_VERSION);
        CHECK(memcmp(res.bytes, expected, sizeof(expected) - 1u) == 0);
        CHECK(sha_matches(res.identity.source_sha256, v_basic,
                          (uint32_t)(sizeof(v_basic) - 1u)));
        span = rewrite_map_span_at_orig(&res, pos);
        CHECK(span != NULL);
        if (span != NULL) {
            CHECK_U32(span->kind, REWRITE_SPAN_TOKEN);
            CHECK_U32(span->rule_id, 29u);
            CHECK_U32(span->orig_offset, pos);
        }
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }

    st = do_rewrite("ma00_colors.nss", v_colors,
                    (uint32_t)(sizeof(v_colors) - 1u),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        static const char expected[] =
            "SetTextEXH();SetTextEXH();SetTextAH(1);";
        const RewriteSpan *first;
        const RewriteSpan *second;

        CHECK_U32(res.byte_count, (uint32_t)(sizeof(expected) - 1u));
        CHECK_U32(res.changes, 2u);
        CHECK(memcmp(res.bytes, expected, sizeof(expected) - 1u) == 0);
        first = rewrite_map_span_at_orig(&res, 0u);
        second = rewrite_map_span_at_orig(&res,
            (uint32_t)strlen("SetTextEXCColor(\"RED\");"));
        CHECK(first != NULL);
        CHECK(second != NULL);
        if (first != NULL) {
            CHECK_U32(first->kind, REWRITE_SPAN_STATEMENT);
            CHECK_U32(first->rule_id, REWRITE_RULE_STATEMENT_RED);
            CHECK_U32(first->orig_len, 23u);
            CHECK_U32(first->conv_len, 13u);
        }
        if (second != NULL) {
            CHECK_U32(second->kind, REWRITE_SPAN_STATEMENT);
            CHECK_U32(second->rule_id, REWRITE_RULE_STATEMENT_DARK);
            CHECK_U32(second->orig_len, 27u);
            CHECK_U32(second->conv_len, 13u);
        }
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }

    st = do_rewrite("ma00_boundary.nss", v_boundary,
                    (uint32_t)(sizeof(v_boundary) - 1u),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        static const char expected[] =
            "xSetTextA(1) TypeBeginX(1) Fw(1) NwH(1) SetFwC";
        CHECK_U32(res.byte_count, (uint32_t)(sizeof(expected) - 1u));
        CHECK_U32(res.changes, 1u);
        CHECK(memcmp(res.bytes, expected, sizeof(expected) - 1u) == 0);
        rewrite_map_free(&res);
    }

    all_len = build_all_rules(all_buf, (uint32_t)sizeof(all_buf));
    CHECK(all_len != 0u);
    if (all_len != 0u) {
        compare_runtime("ma00_allrules.nss", all_buf, all_len);
        st = do_rewrite("ma00_allrules.nss", all_buf, all_len,
                        REWRITE_DIRECTION_HORIZONTAL, &res);
        CHECK(st == REWRITE_OK);
        if (st == REWRITE_OK) {
            CHECK_U32(res.changes, 46u);
            CHECK_U32(res.identity.rewritten_flag, 1u);
            check_map_consistent(&res);
            rewrite_map_free(&res);
        }
    }
}

static void test_inserted_mapping(void)
{
    static const char growth[] = "SetTextA(\"a\");SetTextA(\"b\");";
    static const char shrink[] =
        "SetTextEXCColor(\"RED\");SetTextA(1);";
    RewriteResult res;
    RewriteStatus st;
    const RewriteSpan *s0;
    const RewriteSpan *s1;

    g_case = "inserted_length_mapping";
    ++g_cases;

    compare_runtime("ma00_growth.nss", (const uint8_t *)growth,
                    (uint32_t)strlen(growth));
    st = do_rewrite("ma00_growth.nss", (const uint8_t *)growth,
                    (uint32_t)strlen(growth),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        uint32_t mapped = 0u;

        CHECK_U32(res.original_size, 28u);
        CHECK_U32(res.byte_count, 30u);
        CHECK_U32(res.changes, 2u);
        CHECK_U32(res.span_count, 4u);

        s0 = rewrite_map_span_at_orig(&res, 0u);
        s1 = rewrite_map_span_at_orig(&res, 14u);
        CHECK(s0 != NULL);
        CHECK(s1 != NULL);
        if (s0 != NULL) {
            CHECK_U32(s0->kind, REWRITE_SPAN_TOKEN);
            CHECK_U32(s0->orig_offset, 0u);
            CHECK_U32(s0->orig_len, 8u);
            CHECK_U32(s0->conv_offset, 0u);
            CHECK_U32(s0->conv_len, 9u);
            CHECK_U32(s0->conv_len - s0->orig_len, 1u);
        }
        if (s1 != NULL) {
            CHECK_U32(s1->kind, REWRITE_SPAN_TOKEN);
            CHECK_U32(s1->orig_offset, 14u);
            CHECK_U32(s1->orig_len, 8u);
            CHECK_U32(s1->conv_offset, 15u);
            CHECK_U32(s1->conv_len, 9u);
            CHECK_U32(s1->conv_len - s1->orig_len, 1u);
        }

        /* The inserted 'H' at converted offsets 8 and 23 belongs to the
         * original statement start; '(' after it keeps its exact 1:1 map. */
        CHECK_U32(res.bytes[8], (uint8_t)'H');
        CHECK_U32(res.bytes[23], (uint8_t)'H');
        CHECK(rewrite_map_conv_to_orig(&res, 8u, &mapped) == REWRITE_OK);
        CHECK_U32(mapped, 0u);
        CHECK(rewrite_map_conv_to_orig(&res, 23u, &mapped) == REWRITE_OK);
        CHECK_U32(mapped, 14u);
        CHECK(rewrite_map_orig_to_conv(&res, 8u, &mapped) == REWRITE_OK);
        CHECK_U32(mapped, 9u);
        CHECK(rewrite_map_conv_to_orig(&res, 9u, &mapped) == REWRITE_OK);
        CHECK_U32(mapped, 8u);
        CHECK(rewrite_map_orig_to_conv(&res, 22u, &mapped) == REWRITE_OK);
        CHECK_U32(mapped, 24u);
        CHECK(rewrite_map_conv_to_orig(&res, 24u, &mapped) == REWRITE_OK);
        CHECK_U32(mapped, 22u);
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }

    /* A shrinking statement shows the symmetric convention: every generated
     * byte maps to the statement start, positions after it shift back 1:1. */
    compare_runtime("ma00_shrink.nss", (const uint8_t *)shrink,
                    (uint32_t)strlen(shrink));
    st = do_rewrite("ma00_shrink.nss", (const uint8_t *)shrink,
                    (uint32_t)strlen(shrink),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        static const char expected[] = "SetTextEXH();SetTextAH(1);";
        uint32_t red_len = (uint32_t)strlen("SetTextEXCColor(\"RED\");");
        uint32_t mapped = 0u;
        const RewriteSpan *span = rewrite_map_span_at_orig(&res, 0u);

        CHECK_U32(res.byte_count, (uint32_t)(sizeof(expected) - 1u));
        CHECK_U32(res.changes, 2u);
        CHECK(memcmp(res.bytes, expected, sizeof(expected) - 1u) == 0);
        CHECK(span != NULL);
        if (span != NULL) {
            CHECK_U32(span->kind, REWRITE_SPAN_STATEMENT);
            CHECK_U32(span->rule_id, REWRITE_RULE_STATEMENT_RED);
            CHECK_U32(span->orig_len, red_len);
            CHECK_U32(span->conv_len, 13u);
        }
        CHECK(rewrite_map_conv_to_orig(&res, 12u, &mapped) == REWRITE_OK);
        CHECK_U32(mapped, 0u);
        CHECK(rewrite_map_orig_to_conv(&res, red_len, &mapped) == REWRITE_OK);
        CHECK_U32(mapped, 13u);
        CHECK(rewrite_map_conv_to_orig(&res, 13u, &mapped) == REWRITE_OK);
        CHECK_U32(mapped, red_len);
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }
}

static void test_multibyte_boundaries(void)
{
    static const uint8_t gbk_test[] = {0xB2, 0xE2, 0xCA, 0xD4};
    static const uint8_t gbk_you[] = {0xC4, 0xE3};
    static const uint8_t sjis_a[] = {0x82, 0xA0};
    static const uint8_t sjis_pair[] = {0xE0, 0x40};
    static const uint8_t swallowed[] = {
        0x81, 'S', 'e', 't', 'T', 'e', 'x', 't', 'A', '(', '4', ')', ';'
    };
    static const uint8_t not_rewritten[] = "SetTextAH(4";
    static const uint8_t threshold_ok[] = {
        0x81, '(', 'S', 'e', 't', 'T', 'e', 'x', 't', 'A', 'H',
        '(', '5', ')', ';'
    };
    static const uint8_t edge_threshold[] = {
        0x81, '(', 'F', 'w', 'C', '(', '1', ')', ';'
    };
    static const uint8_t edge_swallow[] = {
        0x81, 'S', 'e', 't', 'T', 'e', 'x', 't', 'A', '(', '1', ')'
    };
    static const uint8_t edge_pair_rewrite[] = {
        0x82, 0xA0, 'F', 'w', 'C', '(', '1', ')'
    };
    static const uint8_t edge_truncated[] = {0x81};
    RewriteResult res;
    RewriteStatus st;

    g_case = "multibyte_boundaries";
    ++g_cases;

    compare_runtime("ma00_mb.nss", v_multibyte,
                    (uint32_t)sizeof(v_multibyte));
    st = do_rewrite("ma00_mb.nss", v_multibyte,
                    (uint32_t)sizeof(v_multibyte),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        CHECK_U32(res.changes, 5u);
        CHECK(contains_bytes(res.bytes, res.byte_count, gbk_test,
                             (uint32_t)sizeof(gbk_test)));
        CHECK(contains_bytes(res.bytes, res.byte_count, gbk_you,
                             (uint32_t)sizeof(gbk_you)));
        CHECK(contains_bytes(res.bytes, res.byte_count, sjis_a,
                             (uint32_t)sizeof(sjis_a)));
        CHECK(contains_bytes(res.bytes, res.byte_count, sjis_pair,
                             (uint32_t)sizeof(sjis_pair)));
        CHECK(contains_bytes(res.bytes, res.byte_count, swallowed,
                             (uint32_t)sizeof(swallowed)));
        CHECK(!contains_bytes(res.bytes, res.byte_count, not_rewritten,
                              (uint32_t)sizeof(not_rewritten) - 1u));
        CHECK(contains_bytes(res.bytes, res.byte_count, threshold_ok,
                             (uint32_t)sizeof(threshold_ok)));
        CHECK(res.byte_count != 0u);
        if (res.byte_count != 0u) {
            CHECK_U32(res.bytes[res.byte_count - 1u], 0x81u);
        }
        CHECK(rewrite_map_span_at_orig(&res, 0u) != NULL);
        if (rewrite_map_span_at_orig(&res, 0u) != NULL) {
            CHECK_U32(rewrite_map_span_at_orig(&res, 0u)->kind,
                      REWRITE_SPAN_COPY);
        }
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }

    compare_runtime("ma00_edge1.nss", edge_threshold,
                    (uint32_t)sizeof(edge_threshold));
    st = do_rewrite("ma00_edge1.nss", edge_threshold,
                    (uint32_t)sizeof(edge_threshold),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        static const uint8_t expected[] = {
            0x81, '(', 'F', 'w', 'H', '(', '1', ')', ';'
        };
        CHECK_U32(res.changes, 1u);
        CHECK_U32(res.byte_count, (uint32_t)sizeof(expected));
        CHECK(memcmp(res.bytes, expected, sizeof(expected)) == 0);
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }

    compare_runtime("ma00_edge2.nss", edge_swallow,
                    (uint32_t)sizeof(edge_swallow));
    st = do_rewrite("ma00_edge2.nss", edge_swallow,
                    (uint32_t)sizeof(edge_swallow),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        CHECK_U32(res.changes, 0u);
        CHECK_U32(res.byte_count, (uint32_t)sizeof(edge_swallow));
        CHECK(memcmp(res.bytes, edge_swallow, sizeof(edge_swallow)) == 0);
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }

    compare_runtime("ma00_edge3.nss", edge_pair_rewrite,
                    (uint32_t)sizeof(edge_pair_rewrite));
    st = do_rewrite("ma00_edge3.nss", edge_pair_rewrite,
                    (uint32_t)sizeof(edge_pair_rewrite),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        static const uint8_t expected[] = {
            0x82, 0xA0, 'F', 'w', 'H', '(', '1', ')'
        };
        CHECK_U32(res.changes, 1u);
        CHECK_U32(res.byte_count, (uint32_t)sizeof(expected));
        CHECK(memcmp(res.bytes, expected, sizeof(expected)) == 0);
        CHECK(rewrite_map_span_at_orig(&res, 0u) != NULL);
        if (rewrite_map_span_at_orig(&res, 0u) != NULL) {
            CHECK_U32(rewrite_map_span_at_orig(&res, 0u)->kind,
                      REWRITE_SPAN_COPY);
            CHECK_U32(rewrite_map_span_at_orig(&res, 0u)->orig_len, 2u);
        }
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }

    compare_runtime("ma00_edge4.nss", edge_truncated,
                    (uint32_t)sizeof(edge_truncated));
    st = do_rewrite("ma00_edge4.nss", edge_truncated,
                    (uint32_t)sizeof(edge_truncated),
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        CHECK_U32(res.changes, 0u);
        CHECK_U32(res.byte_count, 1u);
        CHECK_U32(res.bytes[0], 0x81u);
        check_map_consistent(&res);
        rewrite_map_free(&res);
    }
}

static void test_identity_cache_invalidation(void)
{
    static const uint8_t src_a[] = "SetTextA(\"hi\"); FwC(1);";
    static const uint8_t src_b[] = "SetTextA(\"bye\"); NwL(2);";
    const uint32_t len_a = (uint32_t)(sizeof(src_a) - 1u);
    const uint32_t len_b = (uint32_t)(sizeof(src_b) - 1u);
    const char *path = "ma00_cache.nss";
    RewriteResult cached;
    RewriteRequest req;
    RewriteStatus st;
    unsigned rebuilds = 0u;
    int valid = 0;
    uint8_t hash_a[REWRITE_SHA256_BYTES];

    g_case = "identity_cache_invalidation";
    ++g_cases;
    memset(&cached, 0, sizeof(cached));

    /* Initial cache fill. */
    st = do_rewrite(path, src_a, len_a, REWRITE_DIRECTION_HORIZONTAL, &cached);
    CHECK(st == REWRITE_OK);
    if (st != REWRITE_OK) return;
    valid = 1;
    ++rebuilds;
    CHECK_U32(cached.identity.direction_flag, REWRITE_DIRECTION_HORIZONTAL);
    CHECK_U32(cached.identity.rewrite_rule_version, REWRITE_RULE_VERSION);
    CHECK_U32(cached.identity.rewritten_flag, 1u);
    CHECK(sha_matches(cached.identity.source_sha256, src_a, len_a));
    rewrite_map_sha256(src_a, len_a, hash_a);

    /* Same identity hits the cache without rebuild. */
    CHECK(rewrite_map_validate(&cached.identity, src_a, len_a,
                               REWRITE_DIRECTION_HORIZONTAL,
                               REWRITE_RULE_VERSION) == REWRITE_OK);
    CHECK_U32(rebuilds, 1u);
    CHECK(valid == 1);

    /* Each mismatch is explicit and does not pretend to be a hit. */
    CHECK(rewrite_map_validate(&cached.identity, src_a, len_a,
                               REWRITE_DIRECTION_VERTICAL,
                               REWRITE_RULE_VERSION) ==
          REWRITE_ERR_DIRECTION_MISMATCH);
    CHECK(rewrite_map_validate(&cached.identity, src_a, len_a,
                               REWRITE_DIRECTION_HORIZONTAL, 2u) ==
          REWRITE_ERR_RULE_VERSION);
    CHECK(rewrite_map_validate(&cached.identity, src_b, len_b,
                               REWRITE_DIRECTION_HORIZONTAL,
                               REWRITE_RULE_VERSION) ==
          REWRITE_ERR_SOURCE_MISMATCH);
    CHECK(rewrite_map_validate(&cached.identity, src_a, len_a, 2u,
                               REWRITE_RULE_VERSION) ==
          REWRITE_ERR_DIRECTION_INVALID);
    CHECK(rewrite_map_validate(NULL, src_a, len_a,
                               REWRITE_DIRECTION_HORIZONTAL,
                               REWRITE_RULE_VERSION) == REWRITE_ERR_ARGUMENT);

    /* Direction change invalidates and rebuilds as vertical pass-through. */
    if (rewrite_map_validate(&cached.identity, src_a, len_a,
                             REWRITE_DIRECTION_VERTICAL,
                             REWRITE_RULE_VERSION) != REWRITE_OK) {
        rewrite_map_free(&cached);
        valid = 0;
    }
    CHECK(valid == 0);
    st = do_rewrite(path, src_a, len_a, REWRITE_DIRECTION_VERTICAL, &cached);
    CHECK(st == REWRITE_OK);
    if (st != REWRITE_OK) return;
    valid = 1;
    ++rebuilds;
    CHECK_U32(rebuilds, 2u);
    CHECK_U32(cached.identity.direction_flag, REWRITE_DIRECTION_VERTICAL);
    CHECK_U32(cached.identity.rewritten_flag, 0u);
    CHECK_U32(cached.changes, 0u);
    CHECK_U32(cached.byte_count, len_a);
    CHECK(memcmp(cached.bytes, src_a, len_a) == 0);
    check_map_consistent(&cached);
    CHECK(rewrite_map_validate(&cached.identity, src_a, len_a,
                               REWRITE_DIRECTION_VERTICAL,
                               REWRITE_RULE_VERSION) == REWRITE_OK);
    CHECK(rewrite_map_validate(&cached.identity, src_a, len_a,
                               REWRITE_DIRECTION_HORIZONTAL,
                               REWRITE_RULE_VERSION) ==
          REWRITE_ERR_DIRECTION_MISMATCH);

    /* Switch back to horizontal: another invalidation/rebuild. */
    if (rewrite_map_validate(&cached.identity, src_a, len_a,
                             REWRITE_DIRECTION_HORIZONTAL,
                             REWRITE_RULE_VERSION) != REWRITE_OK) {
        rewrite_map_free(&cached);
        valid = 0;
    }
    CHECK(valid == 0);
    st = do_rewrite(path, src_a, len_a, REWRITE_DIRECTION_HORIZONTAL, &cached);
    CHECK(st == REWRITE_OK);
    if (st != REWRITE_OK) return;
    valid = 1;
    ++rebuilds;
    CHECK_U32(rebuilds, 3u);
    CHECK_U32(cached.identity.rewritten_flag, 1u);
    CHECK(rewrite_map_validate(&cached.identity, src_a, len_a,
                               REWRITE_DIRECTION_HORIZONTAL,
                               REWRITE_RULE_VERSION) == REWRITE_OK);

    /* Updated source bytes invalidate the cached entry and rebuild. */
    CHECK(rewrite_map_validate(&cached.identity, src_b, len_b,
                               REWRITE_DIRECTION_HORIZONTAL,
                               REWRITE_RULE_VERSION) ==
          REWRITE_ERR_SOURCE_MISMATCH);
    if (rewrite_map_validate(&cached.identity, src_b, len_b,
                             REWRITE_DIRECTION_HORIZONTAL,
                             REWRITE_RULE_VERSION) != REWRITE_OK) {
        rewrite_map_free(&cached);
        valid = 0;
    }
    CHECK(valid == 0);
    st = do_rewrite(path, src_b, len_b, REWRITE_DIRECTION_HORIZONTAL, &cached);
    CHECK(st == REWRITE_OK);
    if (st != REWRITE_OK) return;
    valid = 1;
    ++rebuilds;
    CHECK_U32(rebuilds, 4u);
    CHECK(sha_matches(cached.identity.source_sha256, src_b, len_b));
    CHECK(!sha_matches(cached.identity.source_sha256, src_a, len_a));
    CHECK(rewrite_map_validate(&cached.identity, src_b, len_b,
                               REWRITE_DIRECTION_HORIZONTAL,
                               REWRITE_RULE_VERSION) == REWRITE_OK);
    CHECK(rewrite_map_validate(&cached.identity, src_a, len_a,
                               REWRITE_DIRECTION_HORIZONTAL,
                               REWRITE_RULE_VERSION) ==
          REWRITE_ERR_SOURCE_MISMATCH);
    CHECK(contains_bytes(cached.bytes, cached.byte_count,
                         (const uint8_t *)"SetTextAH(\"bye\")",
                         (uint32_t)strlen("SetTextAH(\"bye\")")));
    check_map_consistent(&cached);

    /* Request-level expected hash guard rejects a stale source before output. */
    memset(&req, 0, sizeof(req));
    req.guest_path = path;
    req.source = src_b;
    req.source_size = len_b;
    req.direction_flag = REWRITE_DIRECTION_HORIZONTAL;
    req.rewrite_rule_version = REWRITE_RULE_VERSION;
    req.expected_source_sha256 = hash_a;
    {
        RewriteResult guarded;
        memset(&guarded, 0, sizeof(guarded));
        st = rewrite_map_rewrite(&req, &guarded);
        CHECK(st == REWRITE_ERR_SOURCE_MISMATCH);
        CHECK(guarded.bytes == NULL);
        CHECK_U32(guarded.byte_count, 0u);
        CHECK_U32(guarded.span_count, 0u);
        req.expected_source_sha256 = cached.identity.source_sha256;
        st = rewrite_map_rewrite(&req, &guarded);
        CHECK(st == REWRITE_OK);
        if (st == REWRITE_OK) {
            CHECK(memcmp(guarded.bytes, cached.bytes,
                         cached.byte_count) == 0);
            check_map_consistent(&guarded);
            rewrite_map_free(&guarded);
        }
    }

    /* Rule-version mismatch: unsupported request and old cached identity both
     * fail explicitly, then a current-rule rebuild succeeds. */
    memset(&req, 0, sizeof(req));
    req.guest_path = path;
    req.source = src_b;
    req.source_size = len_b;
    req.direction_flag = REWRITE_DIRECTION_HORIZONTAL;
    req.rewrite_rule_version = 2u;
    {
        RewriteResult rejected;
        memset(&rejected, 0, sizeof(rejected));
        st = rewrite_map_rewrite(&req, &rejected);
        CHECK(st == REWRITE_ERR_RULE_VERSION);
        CHECK(rejected.bytes == NULL);
        CHECK_U32(rejected.byte_count, 0u);
    }
    {
        RewriteIdentity old = cached.identity;
        old.rewrite_rule_version = 2u;
        CHECK(rewrite_map_validate(&old, src_b, len_b,
                                   REWRITE_DIRECTION_HORIZONTAL,
                                   REWRITE_RULE_VERSION) ==
              REWRITE_ERR_RULE_MISMATCH);
        if (rewrite_map_validate(&old, src_b, len_b,
                                 REWRITE_DIRECTION_HORIZONTAL,
                                 REWRITE_RULE_VERSION) != REWRITE_OK) {
            rewrite_map_free(&cached);
            valid = 0;
        }
        CHECK(valid == 0);
        st = do_rewrite(path, src_b, len_b,
                        REWRITE_DIRECTION_HORIZONTAL, &cached);
        CHECK(st == REWRITE_OK);
        if (st != REWRITE_OK) return;
        valid = 1;
        ++rebuilds;
        CHECK_U32(rebuilds, 5u);
        CHECK_U32(cached.identity.rewrite_rule_version, REWRITE_RULE_VERSION);
        CHECK(rewrite_map_validate(&cached.identity, src_b, len_b,
                                   REWRITE_DIRECTION_HORIZONTAL,
                                   REWRITE_RULE_VERSION) == REWRITE_OK);
        check_map_consistent(&cached);
    }
    rewrite_map_free(&cached);
}

static void test_repeated_rewrite(void)
{
    RewriteResult first;
    RewriteResult second;
    RewriteRequest req;
    RewriteStatus st;
    static const uint8_t already_h[] =
        "SetTextAH(1); TypeBeginHI(2); FwH(3);";

    g_case = "repeated_rewrite_rejected";
    ++g_cases;

    st = do_rewrite("ma00_repeat.nss", v_growth,
                    (uint32_t)(sizeof(v_growth) - 1u),
                    REWRITE_DIRECTION_HORIZONTAL, &first);
    CHECK(st == REWRITE_OK);
    if (st != REWRITE_OK) return;
    CHECK_U32(first.identity.rewritten_flag, 1u);
    CHECK(first.changes != 0u);

    /* Applying the conversion a second time with the carried metadata flag is
     * rejected before allocation/output. */
    memset(&req, 0, sizeof(req));
    req.guest_path = "ma00_repeat.nss";
    req.source = first.bytes;
    req.source_size = first.byte_count;
    req.direction_flag = REWRITE_DIRECTION_HORIZONTAL;
    req.rewrite_rule_version = REWRITE_RULE_VERSION;
    req.input_rewritten_flag = first.identity.rewritten_flag;
    memset(&second, 0, sizeof(second));
    st = rewrite_map_rewrite(&req, &second);
    CHECK(st == REWRITE_ERR_ALREADY_REWRITTEN);
    CHECK(second.bytes == NULL);
    CHECK_U32(second.byte_count, 0u);
    CHECK_U32(second.span_count, 0u);

    req.source = v_growth;
    req.source_size = (uint32_t)(sizeof(v_growth) - 1u);
    memset(&second, 0, sizeof(second));
    st = rewrite_map_rewrite(&req, &second);
    CHECK(st == REWRITE_ERR_ALREADY_REWRITTEN);
    CHECK(second.bytes == NULL);

    req.input_rewritten_flag = 2u;
    st = rewrite_map_rewrite(&req, &second);
    CHECK(st == REWRITE_ERR_ARGUMENT);

    /* A pass-through result has rewritten_flag == 0, so re-running it is an
     * idempotent pass, not an already-rewritten rejection. */
    rewrite_map_free(&first);
    st = do_rewrite("ma00_repeat.nss", v_noop,
                    (uint32_t)(sizeof(v_noop) - 1u),
                    REWRITE_DIRECTION_HORIZONTAL, &first);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        CHECK_U32(first.identity.rewritten_flag, 0u);
        memset(&req, 0, sizeof(req));
        req.guest_path = "ma00_repeat.nss";
        req.source = first.bytes;
        req.source_size = first.byte_count;
        req.direction_flag = REWRITE_DIRECTION_HORIZONTAL;
        req.rewrite_rule_version = REWRITE_RULE_VERSION;
        req.input_rewritten_flag = first.identity.rewritten_flag;
        st = rewrite_map_rewrite(&req, &second);
        CHECK(st == REWRITE_OK);
        if (st == REWRITE_OK) {
            CHECK_U32(second.changes, 0u);
            CHECK_U32(second.identity.rewritten_flag, 0u);
            CHECK_U32(second.byte_count, first.byte_count);
            CHECK(memcmp(second.bytes, first.bytes, first.byte_count) == 0);
            rewrite_map_free(&second);
        }
        rewrite_map_free(&first);
    }

    /* Bytes that already contain H wrappers are not rejected or converted by
     * a byte heuristic when metadata says they are original source. */
    st = do_rewrite("ma00_hsource.nss", already_h,
                    (uint32_t)(sizeof(already_h) - 1u),
                    REWRITE_DIRECTION_HORIZONTAL, &second);
    CHECK(st == REWRITE_OK);
    if (st == REWRITE_OK) {
        CHECK_U32(second.changes, 0u);
        CHECK_U32(second.identity.rewritten_flag, 0u);
        CHECK_U32(second.byte_count, (uint32_t)(sizeof(already_h) - 1u));
        CHECK(memcmp(second.bytes, already_h, sizeof(already_h) - 1u) == 0);
        rewrite_map_free(&second);
    }

    /* Argument validation and lookup error paths. */
    st = rewrite_map_rewrite(NULL, &second);
    CHECK(st == REWRITE_ERR_ARGUMENT);
    st = rewrite_map_rewrite(&req, NULL);
    CHECK(st == REWRITE_ERR_ARGUMENT);
    memset(&req, 0, sizeof(req));
    req.source = NULL;
    req.source_size = 1u;
    req.direction_flag = REWRITE_DIRECTION_HORIZONTAL;
    req.rewrite_rule_version = REWRITE_RULE_VERSION;
    st = rewrite_map_rewrite(&req, &second);
    CHECK(st == REWRITE_ERR_ARGUMENT);
    CHECK(second.bytes == NULL);
    {
        uint32_t mapped = 0u;
        CHECK(rewrite_map_orig_to_conv(NULL, 0u, &mapped) ==
              REWRITE_ERR_ARGUMENT);
        CHECK(rewrite_map_conv_to_orig(NULL, 0u, &mapped) ==
              REWRITE_ERR_ARGUMENT);
        CHECK(rewrite_map_span_at_orig(NULL, 0u) == NULL);
        CHECK(rewrite_map_span_at_conv(NULL, 0u) == NULL);
    }
    CHECK(strcmp(rewrite_map_status_name(REWRITE_ERR_ALREADY_REWRITTEN),
                 "ALREADY_REWRITTEN") == 0);
}

static void emit_vector(const char *name, const uint8_t *data, uint32_t len)
{
    RewriteResult res;
    RewriteStatus st;
    uint8_t digest[REWRITE_SHA256_BYTES];
    char hex[65];

    st = do_rewrite("ma00_vector.nss", data, len,
                    REWRITE_DIRECTION_HORIZONTAL, &res);
    if (st != REWRITE_OK) {
        printf("VECTOR %s error=%s\n", name, rewrite_map_status_name(st));
        return;
    }
    rewrite_map_sha256(res.bytes, res.byte_count, digest);
    hex_encode(digest, REWRITE_SHA256_BYTES, hex);
    printf("VECTOR %s len=%lu changes=%lu spans=%lu sha=%s\n",
           name, (unsigned long)res.byte_count,
           (unsigned long)res.changes, (unsigned long)res.span_count, hex);
    rewrite_map_free(&res);
}

int main(void)
{
    uint8_t all_buf[2048];
    uint32_t all_len;

#ifdef _WIN32
    (void)_putenv_s("B04_HORIZONTAL", "1");
#else
    (void)setenv("B04_HORIZONTAL", "1", 1);
#endif
    if (!b04_horizontal_enabled()) {
        fprintf(stderr, "FAIL setup: B04_HORIZONTAL did not enable runtime\n");
        return 1;
    }

    test_sha256();
    test_no_conversion();
    test_normal_rewrite();
    test_inserted_mapping();
    test_multibyte_boundaries();
    test_identity_cache_invalidation();
    test_repeated_rewrite();

    emit_vector("noop", v_noop, (uint32_t)(sizeof(v_noop) - 1u));
    emit_vector("basic", v_basic, (uint32_t)(sizeof(v_basic) - 1u));
    emit_vector("colors", v_colors, (uint32_t)(sizeof(v_colors) - 1u));
    emit_vector("boundary", v_boundary, (uint32_t)(sizeof(v_boundary) - 1u));
    emit_vector("growth", v_growth, (uint32_t)(sizeof(v_growth) - 1u));
    emit_vector("multibyte", v_multibyte, (uint32_t)sizeof(v_multibyte));
    all_len = build_all_rules(all_buf, (uint32_t)sizeof(all_buf));
    if (all_len != 0u) {
        emit_vector("all_rules", all_buf, all_len);
    }

    if (g_failures == 0u) {
        printf("REWRITE_MAP_SELFTEST PASS cases=%u assertions=%u\n",
               g_cases, g_assertions);
        return 0;
    }
    fprintf(stderr,
            "REWRITE_MAP_SELFTEST FAIL cases=%u assertions=%u failures=%u\n",
            g_cases, g_assertions, g_failures);
    return 1;
}
