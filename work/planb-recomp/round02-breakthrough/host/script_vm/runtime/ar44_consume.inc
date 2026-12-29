#ifndef AR44_CONSUME_INCLUDED
#define AR44_CONSUME_INCLUDED

/*
 * Opt-in precompiled expression parser replacement for t39_fast_eval.c.
 * Include after ar44_expr.inc and ar44_bank.inc, before fe_run.
 *
 * A hit requires an exact full-byte source match in the immutable active bank.
 * The first hit for a row performs a one-time independent parse/compare via
 * p_parse_statement + ar44_same using a per-row GCC atomic flag.  Later hits
 * decode the validated plan into the caller's fresh parser/statement without
 * parsing, host access, or side effects.  Any miss or failed/corrupt row
 * returns 0 and leaves the caller's parser/statement untouched so the existing
 * path runs normally.
 */

enum {
    AR44_CONSUME_MAX_ROWS = 131072,
    AR44_CONSUME_UNVERIFIED = 0,
    AR44_CONSUME_VERIFYING = 1,
    AR44_CONSUME_VERIFIED = 2,
    AR44_CONSUME_FAILED = 3
};

/*
 * Process-lifetime per-row flags.  ar44_shadow_load loads the bank once and
 * never replaces it, so these states have the same immutable lifetime as the
 * rows.  A losing thread that observes VERIFYING returns a normal miss instead
 * of spinning; it will use the existing parser for its current call.
 */
static uint8_t ar44_consume_rows[AR44_CONSUME_MAX_ROWS];

static int ar44_consume_find(const char *src, size_t len,
                             uint32_t *row_out,
                             const uint8_t **plan_out,
                             size_t *plan_len_out)
{
    uint32_t lo = 0u;
    uint32_t hi = ar44_active.count;

    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        const uint8_t *row = ar44_active.index + (size_t)mid * 8u;
        const uint8_t *plan = ar44_active.body + ar44_le32(row);
        int diff = ar44_cmp((const uint8_t *)src, len,
                            ar44_key(plan), ar44_le32(plan + 24u));
        if (diff == 0) {
            *row_out = mid;
            *plan_out = plan;
            *plan_len_out = (size_t)ar44_le32(row + 4u);
            return 1;
        }
        if (diff < 0)
            hi = mid;
        else
            lo = mid + 1u;
    }
    return 0;
}

static int ar44_consume_verify(const uint8_t *plan, size_t plan_len,
                               const FeParser *p)
{
    FeParser check;
    FeParsedStmt stmt;

    if (ar44_expr_plan_validate(plan, plan_len, NULL) !=
        AR44_EXPR_PLAN_OK)
        return 0;
    memset(&check, 0, sizeof(check));
    check.src = p->src;
    check.len = p->len;
    check.status = T39_FE_OK;
    if (!p_parse_statement(&check, &stmt))
        return 0;
    return ar44_same(plan, &check, &stmt);
}

static int ar44_consume_decode(const uint8_t *plan, FeParser *p,
                               FeParsedStmt *s)
{
    uint32_t node_count;
    uint32_t source_len;
    uint32_t i;

    if (plan == NULL || p == NULL || s == NULL)
        return 0;
    node_count = ar44_le32(plan + AR44_OFF_NODE_COUNT);
    source_len = ar44_le32(plan + AR44_OFF_SOURCE_LEN);
    if (node_count > (uint32_t)T39_FE_NODE_CAP ||
        source_len != p->len)
        return 0;

    p->pos = p->len;
    p->node_count = node_count;
    p->depth = 0u;
    p->status = T39_FE_OK;
    p->error_pos = 0u;
    for (i = 0u; i < node_count; ++i) {
        const uint8_t *np = plan + (size_t)AR44_EXPR_PLAN_HEADER_BYTES +
                            (size_t)i * (size_t)AR44_EXPR_PLAN_NODE_BYTES;
        FeNode *node = &p->nodes[i];
        node->kind = np[AR44_NODE_OFF_KIND];
        node->op = np[AR44_NODE_OFF_OP];
        node->a = ar44_le32(np + AR44_NODE_OFF_A);
        node->b = ar44_le32(np + AR44_NODE_OFF_B);
        node->c = ar44_le32(np + AR44_NODE_OFF_C);
        node->off = ar44_le32(np + AR44_NODE_OFF_SRC);
        node->len = ar44_le32(np + AR44_NODE_OFF_LEN);
        node->number = ar44_load_double(np + AR44_NODE_OFF_NUMBER);
    }

    memset(s, 0, sizeof(*s));
    s->action = (FeAction)ar44_le32(plan + AR44_OFF_ACTION);
    s->rhs = ar44_le32(plan + AR44_OFF_RHS);
    s->target_off = ar44_le32(plan + AR44_OFF_TARGET_OFF);
    s->target_len = ar44_le32(plan + AR44_OFF_TARGET_LEN);
    {
        uint32_t tn = ar44_le32(plan + AR44_OFF_RESERVED);
        s->target_node = tn == 0u ? UINT32_MAX : tn - 1u;
    }
    return 1;
}

static int ar44_consume(FeParser *p, FeParsedStmt *s)
{
    uint32_t row = 0u;
    const uint8_t *plan = NULL;
    size_t plan_len = 0u;
    uint8_t expected;
    uint8_t state;

    if (p == NULL || s == NULL || p->src == NULL || p->len == 0u ||
        ar44_active.count == 0u)
        return 0;
    if (!ar44_consume_find(p->src, p->len, &row, &plan, &plan_len))
        return 0;
    if (row >= (uint32_t)AR44_CONSUME_MAX_ROWS)
        return 0;

    expected = (uint8_t)AR44_CONSUME_UNVERIFIED;
    if (__atomic_compare_exchange_n(&ar44_consume_rows[row], &expected,
                                    (uint8_t)AR44_CONSUME_VERIFYING, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        int ok = ar44_consume_verify(plan, plan_len, p);
        if (ok && !ar44_consume_decode(plan, p, s))
            ok = 0;
        __atomic_store_n(&ar44_consume_rows[row],
                         ok ? (uint8_t)AR44_CONSUME_VERIFIED
                            : (uint8_t)AR44_CONSUME_FAILED,
                         __ATOMIC_RELEASE);
        return ok;
    }

    state = __atomic_load_n(&ar44_consume_rows[row], __ATOMIC_ACQUIRE);
    if (state != (uint8_t)AR44_CONSUME_VERIFIED)
        return 0;
    return ar44_consume_decode(plan, p, s);
}

#endif /* AR44_CONSUME_INCLUDED */
