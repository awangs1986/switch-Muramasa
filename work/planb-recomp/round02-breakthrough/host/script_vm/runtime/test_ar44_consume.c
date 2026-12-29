#include <float.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef AR44_UNIT
#define AR44_UNIT 1
#endif

/* Count only p_parse_statement calls made on the runtime consume/fallback
 * path; the offline plan compiler also uses the parser internally. */
#define p_parse_statement ar44_test_parse_statement_impl
#include "t39_fast_eval.c"
#undef p_parse_statement

static unsigned test_parse_calls;

static int p_parse_statement(FeParser *p, FeParsedStmt *s)
{
    ++test_parse_calls;
    return ar44_test_parse_statement_impl(p, s);
}

#include "ar44_consume.inc"

static unsigned g_checks;

static void check(int cond, const char *msg)
{
    ++g_checks;
    if (!cond) {
        fprintf(stderr, "FAIL[%u]: %s\n", g_checks, msg);
        exit(1);
    }
}

typedef struct TestHost {
    double x;
    double y;
    unsigned set_num_calls;
} TestHost;

static int test_set_num(void *ctx, const char *name, double value)
{
    TestHost *h = (TestHost *)ctx;
    ++h->set_num_calls;
    if (strcmp(name, "$x") == 0) {
        h->x = value;
        return 1;
    }
    if (strcmp(name, "$y") == 0) {
        h->y = value;
        return 1;
    }
    return 0;
}

static int eval_with_consume(TestHost *h, const char *src, size_t len,
                             T39FeResult *out, int *hit_out)
{
    FeParser parser;
    FeParsedStmt stmt;
    FeEval eval;
    T39FeValue value;
    T39FeHost host;
    int hit;

    memset(out, 0, sizeof(*out));
    t39_fe_value_init(&out->value);
    out->status = T39_FE_ERR_ARGUMENT;

    memset(&parser, 0, sizeof(parser));
    parser.src = src;
    parser.len = len;
    parser.status = T39_FE_OK;
    hit = ar44_consume(&parser, &stmt);
    if (!hit) {
        parser.pos = 0u;
        parser.node_count = 0u;
        parser.depth = 0u;
        parser.error_pos = 0u;
        parser.status = T39_FE_OK;
        if (!p_parse_statement(&parser, &stmt)) {
            out->status = parser.status;
            out->error_pos = parser.error_pos;
            fe_publish(&parser, NULL, out);
            if (hit_out != NULL)
                *hit_out = 0;
            return 0;
        }
    }
    if (hit_out != NULL)
        *hit_out = hit;

    memset(&host, 0, sizeof(host));
    host.ctx = h;
    host.set_num = test_set_num;
    host.cache_limit = 0u;

    memset(&eval, 0, sizeof(eval));
    eval.host = &host;
    eval.src = src;
    eval.nodes = parser.nodes;
    eval.node_count = parser.node_count;
    eval.cache_limit = (uint32_t)T39_FE_CACHE_CAP;
    eval.status = T39_FE_OK;
    t39_fe_value_init(&eval.pending.value);
    t39_fe_value_init(&value);

    if (!fe_plan_statement(&eval, &stmt, &value)) {
        out->status = eval.status == T39_FE_OK ? T39_FE_ERR_VALUE
                                               : eval.status;
        out->error_pos = eval.error_pos;
        fe_publish(&parser, &eval, out);
        return 0;
    }
    if (!fe_commit_pending(&eval)) {
        out->status = eval.status;
        out->error_pos = eval.error_pos;
        fe_publish(&parser, &eval, out);
        return 0;
    }
    out->status = T39_FE_OK;
    out->error_pos = 0u;
    fe_copy_value(&out->value, &value);
    fe_publish(&parser, &eval, out);
    return 1;
}

static void put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_u64le(uint8_t *p, uint64_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
    p[4] = (uint8_t)((v >> 32) & 0xffu);
    p[5] = (uint8_t)((v >> 40) & 0xffu);
    p[6] = (uint8_t)((v >> 48) & 0xffu);
    p[7] = (uint8_t)((v >> 56) & 0xffu);
}

static uint64_t test_checksum(const uint8_t *plan, size_t len)
{
    uint64_t hash = 14695981039346656037ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        if (i >= 48u && i < 56u)
            continue;
        hash ^= (uint64_t)plan[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static size_t compile_plan(const char *src, uint8_t *out)
{
    Ar44ExprCompileResult cr;
    T39FeStatus status;
    size_t len = strlen(src);

    memset(&cr, 0, sizeof(cr));
    status = ar44_expr_compile(src, len, out,
                               (size_t)AR44_EXPR_PLAN_MAX_BYTES, &cr);
    check(status == T39_FE_OK && cr.status == T39_FE_OK &&
          cr.plan_len > (size_t)AR44_EXPR_PLAN_HEADER_BYTES,
          "compile plan");
    return cr.plan_len;
}

int main(void)
{
    static uint8_t plan_x[AR44_EXPR_PLAN_MAX_BYTES];
    static uint8_t plan_y[AR44_EXPR_PLAN_MAX_BYTES];
    static uint8_t bank[16384];
    const char *src_x = "$x = 1 + 2";
    const char *src_y = "$y = 4";
    const char *src_mut = "$x = 1 + 3";
    uint8_t sha[32];
    size_t len_x = strlen(src_x);
    size_t len_y = strlen(src_y);
    size_t len_mut = strlen(src_mut);
    size_t nx;
    size_t ny;
    size_t total;
    FeParser p;
    FeParsedStmt s;
    TestHost h;
    T39FeResult r;
    int hit;

    nx = compile_plan(src_x, plan_x);
    ny = compile_plan(src_y, plan_y);
    check(48u + 8u * 2u + nx + ny <= sizeof(bank), "bank buffer fits");

    /* Keep the plan structurally valid and checksum-correct, but make its
     * stored node disagree with the source the independent parser sees. */
    {
        double five = 5.0;
        memcpy(plan_y + (size_t)AR44_EXPR_PLAN_HEADER_BYTES + 24u,
               &five, sizeof(five));
    }
    put_u64le(plan_y + 48u, test_checksum(plan_y, ny));
    check(ar44_expr_plan_validate(plan_y, ny, NULL) ==
          AR44_EXPR_PLAN_OK, "corrupt plan is structurally valid");
    check(ar44_expr_plan_matches(plan_y, ny, src_y, len_y) == 1,
          "corrupt plan keeps exact source identity");

    memset(sha, 0x5a, sizeof(sha));
    memset(bank, 0, sizeof(bank));
    memcpy(bank, "AB44", 4u);
    put_u32le(bank + 4u, 1u);
    put_u32le(bank + 8u, 2u);
    put_u32le(bank + 12u, (uint32_t)(nx + ny));
    memcpy(bank + 16u, sha, sizeof(sha));
    put_u32le(bank + 48u, 0u);
    put_u32le(bank + 52u, (uint32_t)nx);
    put_u32le(bank + 56u, (uint32_t)nx);
    put_u32le(bank + 60u, (uint32_t)ny);
    total = 48u + 8u * 2u + nx + ny;
    memcpy(bank + 64u, plan_x, nx);
    memcpy(bank + 64u + nx, plan_y, ny);

    check(ar44_open_bank(&ar44_active, bank, total, sha) == 1,
          "open active bank");
    check(ar44_active.count == 2u, "active bank has two rows");

    /* Verified first hit: exact match, independent parse + ar44_same once. */
    memset(&h, 0, sizeof(h));
    memset(&p, 0, sizeof(p));
    memset(&s, 0, sizeof(s));
    p.src = src_x;
    p.len = len_x;
    p.status = T39_FE_OK;
    test_parse_calls = 0u;
    check(ar44_consume(&p, &s) == 1, "verified hit returns 1");
    check(test_parse_calls == 1u,
          "first hit verifies with independent parse");
    check(ar44_consume_rows[0] == AR44_CONSUME_VERIFIED,
          "first hit marks row verified once");
    check(p.status == T39_FE_OK && p.pos == len_x &&
          p.node_count == 3u, "first hit decodes parser state");
    check(s.action == FE_ACT_SET && s.rhs == 2u &&
          s.target_off == 0u && s.target_len == 2u,
          "first hit decodes statement");
    check(p.nodes[0].kind == FE_NODE_NUM && p.nodes[0].number == 1.0 &&
          p.nodes[1].kind == FE_NODE_NUM && p.nodes[1].number == 2.0 &&
          p.nodes[2].kind == FE_NODE_BINARY &&
          p.nodes[2].op == FE_BIN_ADD,
          "first hit decodes nodes");
    check(h.set_num_calls == 0u, "consume has no host effect");

    /* Subsequent hit: poisoned p,s become fresh decoded state with no parse. */
    memset(&p, 0xa5, sizeof(p));
    memset(&s, 0x5a, sizeof(s));
    p.src = src_x;
    p.len = len_x;
    test_parse_calls = 0u;
    check(ar44_consume(&p, &s) == 1, "subsequent hit returns 1");
    check(test_parse_calls == 0u, "subsequent hit performs no parse");
    check(p.status == T39_FE_OK && p.pos == len_x &&
          p.node_count == 3u && p.depth == 0u && p.error_pos == 0u,
          "subsequent hit refreshes parser");
    check(s.action == FE_ACT_SET && s.rhs == 2u &&
          s.target_off == 0u && s.target_len == 2u,
          "subsequent hit refreshes statement");
    check(p.nodes[0].number == 1.0 && p.nodes[1].number == 2.0 &&
          p.nodes[2].kind == FE_NODE_BINARY &&
          p.nodes[2].op == FE_BIN_ADD,
          "subsequent hit decodes nodes without parse");

    memset(&h, 0, sizeof(h));
    test_parse_calls = 0u;
    check(eval_with_consume(&h, src_x, len_x, &r, &hit) == 1,
          "evaluate verified hit");
    check(hit == 1 && test_parse_calls == 0u,
          "evaluation uses later hit with no parse");
    check(r.status == T39_FE_OK && r.value.type == T39_FE_NUMBER &&
          r.value.number == 3.0, "verified hit value");
    check(h.x == 3.0 && h.set_num_calls == 1u && r.write_calls == 1u,
          "verified hit commits exactly one write");

    /* Mutation miss: exact input mismatch, untouched p,s, existing path. */
    memset(&p, 0, sizeof(p));
    memset(&s, 0, sizeof(s));
    p.src = src_mut;
    p.len = len_mut;
    p.status = T39_FE_OK;
    test_parse_calls = 0u;
    check(ar44_consume(&p, &s) == 0, "mutated input misses exact match");
    check(test_parse_calls == 0u && p.pos == 0u &&
          p.node_count == 0u && s.action == 0,
          "miss leaves p,s for existing path");
    check(ar44_consume_rows[0] == AR44_CONSUME_VERIFIED,
          "miss does not disturb verified row");

    memset(&h, 0, sizeof(h));
    test_parse_calls = 0u;
    check(eval_with_consume(&h, src_mut, len_mut, &r, &hit) == 1,
          "mutation miss falls back to existing parse");
    check(hit == 0 && test_parse_calls == 1u,
          "existing path parses once on miss");
    check(r.status == T39_FE_OK && r.value.number == 4.0 &&
          h.x == 4.0 && h.set_num_calls == 1u && r.write_calls == 1u,
          "mutation miss writes normal result once");

    /* Corrupted plan: structural validation passes, ar44_same fails at the
     * first hit, row stays failed closed, existing path writes source value. */
    memset(&p, 0, sizeof(p));
    memset(&s, 0, sizeof(s));
    p.src = src_y;
    p.len = len_y;
    p.status = T39_FE_OK;
    test_parse_calls = 0u;
    check(ar44_consume(&p, &s) == 0,
          "corrupted plan fails first-hit verification");
    check(test_parse_calls == 1u,
          "corrupt row independently parsed once");
    check(ar44_consume_rows[1] == AR44_CONSUME_FAILED,
          "corrupt row marked failed");
    check(p.pos == 0u && p.node_count == 0u && s.rhs == 0u,
          "corrupt fail leaves p,s untouched");

    test_parse_calls = 0u;
    check(ar44_consume(&p, &s) == 0, "failed row stays failed");
    check(test_parse_calls == 0u, "failed row is not verified again");

    memset(&h, 0, sizeof(h));
    test_parse_calls = 0u;
    check(eval_with_consume(&h, src_y, len_y, &r, &hit) == 1,
          "corrupted plan falls back to existing path");
    check(hit == 0 && test_parse_calls == 1u,
          "existing path parses once after failed row");
    check(r.status == T39_FE_OK && r.value.number == 4.0 &&
          h.y == 4.0 && h.set_num_calls == 1u && r.write_calls == 1u,
          "corrupted plan not used and normal value written once");
    check(h.y != 5.0, "corrupted planned value never written");

    printf("test_ar44_consume: PASS assertions=%u\n", g_checks);
    return 0;
}
