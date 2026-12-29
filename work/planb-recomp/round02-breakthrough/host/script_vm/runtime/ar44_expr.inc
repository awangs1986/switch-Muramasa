/*
 * AR44 expression plan implementation.
 *
 * This file is included at the END of t39_fast_eval.c so it can reuse the
 * production parser (p_parse_statement), evaluator (fe_plan_statement,
 * fe_commit_pending, fe_publish) and node layout/constants semantically
 * exactly without changing the old translation unit's public ABI.
 */

#ifndef AR44_EXPR_IMPL_INCLUDED
#define AR44_EXPR_IMPL_INCLUDED

#include "ar44_expr.h"

typedef char ar44_double_size_check[(sizeof(double) == 8u) ? 1 : -1];

enum {
    AR44_PLAN_MAGIC = 0x34345845u, /* little-endian bytes "EX44" */
    AR44_OFF_MAGIC = 0,
    AR44_OFF_VERSION = 4,
    AR44_OFF_HEADER_SIZE = 8,
    AR44_OFF_TOTAL_LEN = 12,
    AR44_OFF_FLAGS = 16,
    AR44_OFF_NODE_COUNT = 20,
    AR44_OFF_SOURCE_LEN = 24,
    AR44_OFF_ACTION = 28,
    AR44_OFF_RHS = 32,
    AR44_OFF_TARGET_OFF = 36,
    AR44_OFF_TARGET_LEN = 40,
    AR44_OFF_RESERVED = 44,
    AR44_OFF_CHECKSUM = 48,
    AR44_NODE_OFF_KIND = 0,
    AR44_NODE_OFF_OP = 1,
    AR44_NODE_OFF_RESERVED = 2,
    AR44_NODE_OFF_A = 4,
    AR44_NODE_OFF_B = 8,
    AR44_NODE_OFF_C = 12,
    AR44_NODE_OFF_SRC = 16,
    AR44_NODE_OFF_LEN = 20,
    AR44_NODE_OFF_NUMBER = 24
};

static uint32_t ar44_le32(const uint8_t *p)
{
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t ar44_le64(const uint8_t *p)
{
    return ((uint64_t)p[0]) |
           ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) |
           ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) |
           ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) |
           ((uint64_t)p[7] << 56);
}

static void ar44_store32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void ar44_store64(uint8_t *p, uint64_t v)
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

static double ar44_load_double(const uint8_t *p)
{
    uint64_t bits = ar44_le64(p);
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static void ar44_store_double(uint8_t *p, double value)
{
    uint64_t bits = 0u;
    memcpy(&bits, &value, sizeof(bits));
    ar44_store64(p, bits);
}

static uint64_t ar44_plan_checksum(const uint8_t *plan, size_t len)
{
    uint64_t hash = 14695981039346656037ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        if (i >= (size_t)AR44_OFF_CHECKSUM &&
            i < (size_t)AR44_OFF_CHECKSUM + 8u)
            continue;
        hash ^= (uint64_t)plan[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static size_t ar44_source_offset(uint32_t node_count)
{
    return (size_t)AR44_EXPR_PLAN_HEADER_BYTES +
           (size_t)node_count * (size_t)AR44_EXPR_PLAN_NODE_BYTES;
}

static Ar44ExprPlanError ar44_bad_offset(size_t *out_bad, size_t offset,
                                         Ar44ExprPlanError error)
{
    if (out_bad != NULL)
        *out_bad = offset;
    return error;
}

static int ar44_valid_var_token(const uint8_t *src, uint32_t src_len,
                                uint32_t off, uint32_t len)
{
    const char *text = (const char *)src;
    size_t scan_len = 0u;
    size_t end = 0u;
    int vr;

    if (len == 0u ||
        (uint64_t)off + (uint64_t)len > (uint64_t)src_len)
        return 0;
    vr = fe_scan_var(text, (size_t)src_len, (size_t)off, &scan_len, &end);
    if (vr != 1 || scan_len != (size_t)len ||
        end != (size_t)off + (size_t)len)
        return 0;
    if (fe_name_is_bool(text, (size_t)off, (size_t)len))
        return 0;
    if (fe_name_is_reserved(text, (size_t)off, (size_t)len))
        return 0;
    return 1;
}

static int ar44_valid_string_node(const uint8_t *src, uint32_t src_len,
                                  uint32_t off, uint32_t len,
                                  uint32_t decoded_expected)
{
    size_t base;
    size_t i = 0u;
    size_t decoded = 0u;

    if (off >= src_len ||
        (uint64_t)off + (uint64_t)len > (uint64_t)src_len)
        return 0;
    base = (size_t)off;
    while (i < (size_t)len) {
        uint8_t c = src[base + i];
        if (c == (uint8_t)'\\') {
            uint8_t e;
            if (i + 1u >= (size_t)len)
                return 0;
            e = src[base + i + 1u];
            if (e != (uint8_t)'\\' && e != (uint8_t)'"' &&
                e != (uint8_t)'n' && e != (uint8_t)'r' &&
                e != (uint8_t)'t')
                return 0;
            i += 2u;
        } else {
            if (c == (uint8_t)'"' || c == (uint8_t)'\n' ||
                c == (uint8_t)'\r' || c < 0x20u)
                return 0;
            ++i;
        }
        ++decoded;
        if (decoded >= (size_t)T39_FE_STRING_CAP)
            return 0;
    }
    return decoded == (size_t)decoded_expected;
}

static Ar44ExprPlanError ar44_validate_target(const uint8_t *src,
                                              uint32_t src_len,
                                              uint32_t off, uint32_t len,
                                              size_t *out_bad)
{
    if (len == 0u)
        return ar44_bad_offset(out_bad, AR44_OFF_TARGET_LEN,
                               AR44_EXPR_PLAN_RANGE);
    if (len >= (uint32_t)T39_FE_NAME_CAP)
        return ar44_bad_offset(out_bad, AR44_OFF_TARGET_LEN,
                               AR44_EXPR_PLAN_LIMIT);
    if ((uint64_t)off + (uint64_t)len > (uint64_t)src_len)
        return ar44_bad_offset(out_bad, AR44_OFF_TARGET_OFF,
                               AR44_EXPR_PLAN_RANGE);
    if (!ar44_valid_var_token(src, src_len, off, len))
        return ar44_bad_offset(out_bad, AR44_OFF_TARGET_OFF,
                               AR44_EXPR_PLAN_STATEMENT);
    return AR44_EXPR_PLAN_OK;
}

Ar44ExprPlanError ar44_expr_plan_validate(const uint8_t *plan, size_t plan_len,
                                          size_t *out_bad_offset)
{
    uint32_t version;
    uint32_t header_size;
    uint32_t total_len;
    uint32_t flags;
    uint32_t node_count;
    uint32_t source_len;
    uint32_t action;
    uint32_t rhs;
    uint32_t target_off;
    uint32_t target_len;
    uint32_t target_node;
    const uint8_t *src;
    size_t source_off;
    size_t expected_len;
    size_t i;

    if (out_bad_offset != NULL)
        *out_bad_offset = 0u;
    if (plan == NULL)
        return AR44_EXPR_PLAN_NULL;
    if (plan_len < (size_t)AR44_EXPR_PLAN_HEADER_BYTES)
        return ar44_bad_offset(out_bad_offset, plan_len,
                               AR44_EXPR_PLAN_TRUNCATED);
    if (plan_len > (size_t)AR44_EXPR_PLAN_MAX_BYTES)
        return ar44_bad_offset(out_bad_offset, plan_len,
                               AR44_EXPR_PLAN_LENGTH);

    if (ar44_le32(plan + AR44_OFF_MAGIC) != AR44_PLAN_MAGIC)
        return ar44_bad_offset(out_bad_offset, AR44_OFF_MAGIC,
                               AR44_EXPR_PLAN_MAGIC);
    version = ar44_le32(plan + AR44_OFF_VERSION);
    if (version != (uint32_t)AR44_EXPR_FORMAT_VERSION)
        return ar44_bad_offset(out_bad_offset, AR44_OFF_VERSION,
                               AR44_EXPR_PLAN_VERSION);
    header_size = ar44_le32(plan + AR44_OFF_HEADER_SIZE);
    if (header_size != (uint32_t)AR44_EXPR_PLAN_HEADER_BYTES)
        return ar44_bad_offset(out_bad_offset, AR44_OFF_HEADER_SIZE,
                               AR44_EXPR_PLAN_HEADER);
    total_len = ar44_le32(plan + AR44_OFF_TOTAL_LEN);
    if ((size_t)total_len != plan_len)
        return ar44_bad_offset(out_bad_offset, AR44_OFF_TOTAL_LEN,
                               AR44_EXPR_PLAN_LENGTH);
    flags = ar44_le32(plan + AR44_OFF_FLAGS);
    if (flags != 0u)
        return ar44_bad_offset(out_bad_offset, AR44_OFF_FLAGS,
                               AR44_EXPR_PLAN_HEADER);
    node_count = ar44_le32(plan + AR44_OFF_NODE_COUNT);
    if (node_count > (uint32_t)T39_FE_NODE_CAP)
        return ar44_bad_offset(out_bad_offset, AR44_OFF_NODE_COUNT,
                               AR44_EXPR_PLAN_LIMIT);
    source_len = ar44_le32(plan + AR44_OFF_SOURCE_LEN);
    if (source_len == 0u)
        return ar44_bad_offset(out_bad_offset, AR44_OFF_SOURCE_LEN,
                               AR44_EXPR_PLAN_RANGE);
    if (source_len > (uint32_t)T39_FE_INPUT_CAP)
        return ar44_bad_offset(out_bad_offset, AR44_OFF_SOURCE_LEN,
                               AR44_EXPR_PLAN_LIMIT);
    target_node = ar44_le32(plan + AR44_OFF_RESERVED);

    source_off = ar44_source_offset(node_count);
    expected_len = source_off + (size_t)source_len;
    if (expected_len != plan_len)
        return ar44_bad_offset(out_bad_offset, AR44_OFF_TOTAL_LEN,
                               AR44_EXPR_PLAN_LENGTH);

    src = plan + source_off;
    for (i = 0u; i < (size_t)source_len; ++i) {
        if (src[i] == 0u)
            return ar44_bad_offset(out_bad_offset, source_off + i,
                                   AR44_EXPR_PLAN_RANGE);
    }

    action = ar44_le32(plan + AR44_OFF_ACTION);
    rhs = ar44_le32(plan + AR44_OFF_RHS);
    target_off = ar44_le32(plan + AR44_OFF_TARGET_OFF);
    target_len = ar44_le32(plan + AR44_OFF_TARGET_LEN);
    if (action > (uint32_t)FE_ACT_POST_DEC)
        return ar44_bad_offset(out_bad_offset, AR44_OFF_ACTION,
                               AR44_EXPR_PLAN_STATEMENT);
    if (action == (uint32_t)FE_ACT_EXPR) {
        if (target_off != 0u || target_len != 0u)
            return ar44_bad_offset(out_bad_offset, AR44_OFF_TARGET_OFF,
                                   AR44_EXPR_PLAN_STATEMENT);
        if (target_node != 0u)
            return ar44_bad_offset(out_bad_offset, AR44_OFF_RESERVED,
                                   AR44_EXPR_PLAN_HEADER);
        if (rhs == UINT32_MAX || rhs >= node_count)
            return ar44_bad_offset(out_bad_offset, AR44_OFF_RHS,
                                   AR44_EXPR_PLAN_OPERAND);
    } else {
        if (action <= (uint32_t)FE_ACT_DIV) {
            if (rhs == UINT32_MAX || rhs >= node_count)
                return ar44_bad_offset(out_bad_offset, AR44_OFF_RHS,
                                       AR44_EXPR_PLAN_OPERAND);
        } else {
            if (rhs != UINT32_MAX)
                return ar44_bad_offset(out_bad_offset, AR44_OFF_RHS,
                                       AR44_EXPR_PLAN_STATEMENT);
        }
        {
            Ar44ExprPlanError terr = ar44_validate_target(
                src, source_len, target_off, target_len, out_bad_offset);
            if (terr != AR44_EXPR_PLAN_OK)
                return terr;
        }
        if (target_node != 0u) {
            uint32_t root = target_node - 1u;
            int ok = 0;
            uint32_t depth = 0u;
            while (root < node_count && depth < node_count) {
                const uint8_t *np = plan + (size_t)AR44_EXPR_PLAN_HEADER_BYTES +
                                    (size_t)root * (size_t)AR44_EXPR_PLAN_NODE_BYTES;
                uint8_t kind = np[AR44_NODE_OFF_KIND];
                if (kind == (uint8_t)FE_NODE_INDEX) {
                    root = ar44_le32(np + AR44_NODE_OFF_A);
                    ++depth;
                    continue;
                }
                if (kind == (uint8_t)FE_NODE_VAR)
                    ok = (ar44_le32(np + AR44_NODE_OFF_SRC) == target_off &&
                          ar44_le32(np + AR44_NODE_OFF_LEN) == target_len);
                break;
            }
            if (!ok)
                return ar44_bad_offset(out_bad_offset, AR44_OFF_RESERVED,
                                       AR44_EXPR_PLAN_HEADER);
        }
    }

    for (i = 0u; i < (size_t)node_count; ++i) {
        size_t base = (size_t)AR44_EXPR_PLAN_HEADER_BYTES +
                      i * (size_t)AR44_EXPR_PLAN_NODE_BYTES;
        const uint8_t *np = plan + base;
        uint8_t kind = np[AR44_NODE_OFF_KIND];
        uint8_t op = np[AR44_NODE_OFF_OP];
        uint32_t a = ar44_le32(np + AR44_NODE_OFF_A);
        uint32_t b = ar44_le32(np + AR44_NODE_OFF_B);
        uint32_t c = ar44_le32(np + AR44_NODE_OFF_C);
        uint32_t off = ar44_le32(np + AR44_NODE_OFF_SRC);
        uint32_t len = ar44_le32(np + AR44_NODE_OFF_LEN);
        uint64_t raw_number = ar44_le64(np + AR44_NODE_OFF_NUMBER);
        uint32_t i32 = (uint32_t)i;

        if (np[AR44_NODE_OFF_RESERVED] != 0u ||
            np[AR44_NODE_OFF_RESERVED + 1] != 0u)
            return ar44_bad_offset(out_bad_offset, base + 2u,
                                   AR44_EXPR_PLAN_NODE);
        if (kind < (uint8_t)FE_NODE_NUM ||
            kind > (uint8_t)FE_NODE_CALL)
            return ar44_bad_offset(out_bad_offset, base,
                                   AR44_EXPR_PLAN_NODE);
        if (kind != (uint8_t)FE_NODE_NUM && raw_number != 0u)
            return ar44_bad_offset(out_bad_offset, base + 24u,
                                   AR44_EXPR_PLAN_NODE);

        switch (kind) {
        case FE_NODE_NUM:
            if (op != 0u || a != 0u || b != 0u || c != 0u ||
                off != 0u || len != 0u)
                return ar44_bad_offset(out_bad_offset, base,
                                       AR44_EXPR_PLAN_NODE);
            if (!fe_finite(ar44_load_double(np + AR44_NODE_OFF_NUMBER)))
                return ar44_bad_offset(out_bad_offset, base + 24u,
                                       AR44_EXPR_PLAN_VALUE);
            break;
        case FE_NODE_BOOL:
            if (op != 0u || a > 1u || b != 0u || c != 0u ||
                off != 0u || len != 0u)
                return ar44_bad_offset(out_bad_offset, base,
                                       AR44_EXPR_PLAN_NODE);
            break;
        case FE_NODE_STRING:
            if (op != 0u || b != 0u || c != 0u)
                return ar44_bad_offset(out_bad_offset, base,
                                       AR44_EXPR_PLAN_NODE);
            if (!ar44_valid_string_node(src, source_len, off, len, a))
                return ar44_bad_offset(out_bad_offset, base + 16u,
                                       AR44_EXPR_PLAN_RANGE);
            break;
        case FE_NODE_VAR:
            if (op != 0u || a != 0u || b != 0u || c != 0u)
                return ar44_bad_offset(out_bad_offset, base,
                                       AR44_EXPR_PLAN_NODE);
            if (len == 0u || len >= (uint32_t)T39_FE_NAME_CAP)
                return ar44_bad_offset(out_bad_offset, base + 20u,
                                       AR44_EXPR_PLAN_LIMIT);
            if ((uint64_t)off + (uint64_t)len > (uint64_t)source_len)
                return ar44_bad_offset(out_bad_offset, base + 16u,
                                       AR44_EXPR_PLAN_RANGE);
            if (!ar44_valid_var_token(src, source_len, off, len))
                return ar44_bad_offset(out_bad_offset, base + 16u,
                                       AR44_EXPR_PLAN_NODE);
            break;
        case FE_NODE_UNARY:
            if (op < (uint8_t)FE_UNARY_NEG ||
                op > (uint8_t)FE_UNARY_NOT)
                return ar44_bad_offset(out_bad_offset, base + 1u,
                                       AR44_EXPR_PLAN_NODE);
            if (a >= i32)
                return ar44_bad_offset(out_bad_offset, base + 4u,
                                       AR44_EXPR_PLAN_OPERAND);
            if (b != 0u || c != 0u || off != 0u || len != 0u)
                return ar44_bad_offset(out_bad_offset, base,
                                       AR44_EXPR_PLAN_NODE);
            break;
        case FE_NODE_BINARY:
            if (op < (uint8_t)FE_BIN_ADD ||
                op > (uint8_t)FE_BIN_OR)
                return ar44_bad_offset(out_bad_offset, base + 1u,
                                       AR44_EXPR_PLAN_NODE);
            if (a >= i32 || b >= i32)
                return ar44_bad_offset(out_bad_offset, base + 4u,
                                       AR44_EXPR_PLAN_OPERAND);
            if (c != 0u || off != 0u || len != 0u)
                return ar44_bad_offset(out_bad_offset, base,
                                       AR44_EXPR_PLAN_NODE);
            break;
        case FE_NODE_INDEX:
            if (op != 0u)
                return ar44_bad_offset(out_bad_offset, base + 1u,
                                       AR44_EXPR_PLAN_NODE);
            if (a >= i32 || b >= i32)
                return ar44_bad_offset(out_bad_offset, base + 4u,
                                       AR44_EXPR_PLAN_OPERAND);
            if (c != 0u || len != 0u || off >= source_len)
                return ar44_bad_offset(out_bad_offset, base,
                                       AR44_EXPR_PLAN_NODE);
            break;
        case FE_NODE_CALL:
            if (op < (uint8_t)FE_CALL_STRSTR ||
                op > (uint8_t)FE_CALL_VARIABLE_VALUE)
                return ar44_bad_offset(out_bad_offset, base + 1u,
                                       AR44_EXPR_PLAN_NODE);
            if (a >= i32 ||
                (b != UINT32_MAX && b >= i32) ||
                (c != UINT32_MAX && c >= i32))
                return ar44_bad_offset(out_bad_offset, base + 4u,
                                       AR44_EXPR_PLAN_OPERAND);
            if (len != 0u || off >= source_len)
                return ar44_bad_offset(out_bad_offset, base + 16u,
                                       AR44_EXPR_PLAN_RANGE);
            if (op == (uint8_t)FE_CALL_STRSTR) {
                if (b == UINT32_MAX || c != UINT32_MAX)
                    return ar44_bad_offset(out_bad_offset, base + 8u,
                                           AR44_EXPR_PLAN_NODE);
            } else if (op == (uint8_t)FE_CALL_COUNT) {
                if (b != UINT32_MAX || c != UINT32_MAX)
                    return ar44_bad_offset(out_bad_offset, base + 8u,
                                           AR44_EXPR_PLAN_NODE);
            } else {
                if (b == UINT32_MAX)
                    return ar44_bad_offset(out_bad_offset, base + 8u,
                                           AR44_EXPR_PLAN_NODE);
            }
            break;
        default:
            return ar44_bad_offset(out_bad_offset, base,
                                   AR44_EXPR_PLAN_NODE);
        }
    }

    if (ar44_le64(plan + AR44_OFF_CHECKSUM) !=
        ar44_plan_checksum(plan, plan_len))
        return ar44_bad_offset(out_bad_offset, AR44_OFF_CHECKSUM,
                               AR44_EXPR_PLAN_CHECKSUM);
    return AR44_EXPR_PLAN_OK;
}

T39FeStatus ar44_expr_compile(const char *src, size_t len,
                              uint8_t *plan_out, size_t plan_cap,
                              Ar44ExprCompileResult *out)
{
    Ar44ExprCompileResult local;
    Ar44ExprCompileResult *res = out != NULL ? out : &local;
    FeParser parser;
    FeParsedStmt stmt;
    size_t i;
    size_t total;
    size_t source_off;
    uint64_t checksum;

    memset(res, 0, sizeof(*res));
    res->status = T39_FE_ERR_ARGUMENT;
    if (plan_out != NULL && plan_cap > 0u) {
        size_t clear = plan_cap < (size_t)AR44_EXPR_PLAN_MAX_BYTES
                           ? plan_cap
                           : (size_t)AR44_EXPR_PLAN_MAX_BYTES;
        memset(plan_out, 0, clear);
    }
    if (plan_out == NULL || src == NULL || len == 0u) {
        res->status = T39_FE_ERR_ARGUMENT;
        return res->status;
    }
    if (len > (size_t)T39_FE_INPUT_CAP) {
        res->status = T39_FE_ERR_LIMIT;
        res->error_pos = (size_t)T39_FE_INPUT_CAP;
        return res->status;
    }
    for (i = 0u; i < len; ++i) {
        if (src[i] == '\0') {
            res->status = T39_FE_ERR_SYNTAX;
            res->error_pos = i;
            return res->status;
        }
    }

    memset(&parser, 0, sizeof(parser));
    parser.src = src;
    parser.len = len;
    parser.status = T39_FE_OK;
    if (!p_parse_statement(&parser, &stmt)) {
        res->status = parser.status;
        res->error_pos = parser.error_pos;
        res->nodes = parser.node_count;
        res->plan_len = 0u;
        return res->status;
    }

    total = (size_t)AR44_EXPR_PLAN_HEADER_BYTES +
            (size_t)parser.node_count *
                (size_t)AR44_EXPR_PLAN_NODE_BYTES +
            len;
    if (total > (size_t)AR44_EXPR_PLAN_MAX_BYTES) {
        res->status = T39_FE_ERR_LIMIT;
        res->nodes = parser.node_count;
        return res->status;
    }
    if (plan_cap < total) {
        res->status = T39_FE_ERR_LIMIT;
        res->nodes = parser.node_count;
        return res->status;
    }

    memset(plan_out, 0, total);
    ar44_store32(plan_out + AR44_OFF_MAGIC, (uint32_t)AR44_PLAN_MAGIC);
    ar44_store32(plan_out + AR44_OFF_VERSION,
                 (uint32_t)AR44_EXPR_FORMAT_VERSION);
    ar44_store32(plan_out + AR44_OFF_HEADER_SIZE,
                 (uint32_t)AR44_EXPR_PLAN_HEADER_BYTES);
    ar44_store32(plan_out + AR44_OFF_TOTAL_LEN, (uint32_t)total);
    ar44_store32(plan_out + AR44_OFF_FLAGS, 0u);
    ar44_store32(plan_out + AR44_OFF_NODE_COUNT, parser.node_count);
    ar44_store32(plan_out + AR44_OFF_SOURCE_LEN, (uint32_t)len);
    ar44_store32(plan_out + AR44_OFF_ACTION, (uint32_t)stmt.action);
    ar44_store32(plan_out + AR44_OFF_RHS, stmt.rhs);
    ar44_store32(plan_out + AR44_OFF_TARGET_OFF, stmt.target_off);
    ar44_store32(plan_out + AR44_OFF_TARGET_LEN, stmt.target_len);
    ar44_store32(plan_out + AR44_OFF_RESERVED,
                 stmt.target_node == UINT32_MAX ? 0u
                                                : stmt.target_node + 1u);
    ar44_store32(plan_out + AR44_OFF_CHECKSUM, 0u);
    ar44_store32(plan_out + AR44_OFF_CHECKSUM + 4u, 0u);

    source_off = ar44_source_offset(parser.node_count);
    for (i = 0u; i < (size_t)parser.node_count; ++i) {
        const FeNode *node = &parser.nodes[i];
        uint8_t *np = plan_out + (size_t)AR44_EXPR_PLAN_HEADER_BYTES +
                      i * (size_t)AR44_EXPR_PLAN_NODE_BYTES;
        np[AR44_NODE_OFF_KIND] = node->kind;
        np[AR44_NODE_OFF_OP] = node->op;
        ar44_store32(np + AR44_NODE_OFF_A, node->a);
        ar44_store32(np + AR44_NODE_OFF_B, node->b);
        ar44_store32(np + AR44_NODE_OFF_C, node->c);
        ar44_store32(np + AR44_NODE_OFF_SRC, node->off);
        ar44_store32(np + AR44_NODE_OFF_LEN, node->len);
        ar44_store_double(np + AR44_NODE_OFF_NUMBER, node->number);
    }
    if (len != 0u)
        memcpy(plan_out + source_off, src, len);
    checksum = ar44_plan_checksum(plan_out, total);
    ar44_store64(plan_out + AR44_OFF_CHECKSUM, checksum);

    res->status = T39_FE_OK;
    res->error_pos = 0u;
    res->nodes = parser.node_count;
    res->plan_len = total;
    return T39_FE_OK;
}

static int ar44_plan_identity_equal(const uint8_t *plan, size_t plan_len,
                                    const char *src, size_t len)
{
    uint32_t node_count = ar44_le32(plan + AR44_OFF_NODE_COUNT);
    uint32_t source_len = ar44_le32(plan + AR44_OFF_SOURCE_LEN);
    size_t source_off = ar44_source_offset(node_count);

    (void)plan_len;
    if (src == NULL || len == 0u || len > (size_t)T39_FE_INPUT_CAP)
        return 0;
    if ((size_t)source_len != len)
        return 0;
    return memcmp(plan + source_off, src, len) == 0;
}

int ar44_expr_plan_matches(const uint8_t *plan, size_t plan_len,
                           const char *src, size_t len)
{
    if (ar44_expr_plan_validate(plan, plan_len, NULL) !=
        AR44_EXPR_PLAN_OK)
        return 0;
    return ar44_plan_identity_equal(plan, plan_len, src, len);
}

static void ar44_result_reset(Ar44ExprRunResult *result)
{
    memset(result, 0, sizeof(*result));
    result->outcome = AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE;
    result->plan_error = AR44_EXPR_PLAN_OK;
    result->fe.status = T39_FE_ERR_ARGUMENT;
    t39_fe_value_init(&result->fe.value);
}

static Ar44ExprOutcome ar44_execute_validated(const uint8_t *plan,
                                              size_t plan_len,
                                              const T39FeHost *host,
                                              Ar44ExprRunResult *res)
{
    (void)plan_len;
    FeParser parser;
    FeParsedStmt stmt;
    FeEval eval;
    T39FeValue value;
    uint32_t node_count;
    uint32_t source_len;
    uint32_t action;
    size_t source_off;
    const char *src;
    size_t i;

    if (host == NULL) {
        res->fe.status = T39_FE_ERR_ARGUMENT;
        res->fe.error_pos = 0u;
        res->outcome = AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE;
        res->write_attempts = 0u;
        return res->outcome;
    }

    node_count = ar44_le32(plan + AR44_OFF_NODE_COUNT);
    source_len = ar44_le32(plan + AR44_OFF_SOURCE_LEN);
    action = ar44_le32(plan + AR44_OFF_ACTION);
    source_off = ar44_source_offset(node_count);
    src = (const char *)(plan + source_off);

    memset(&parser, 0, sizeof(parser));
    parser.src = src;
    parser.len = (size_t)source_len;
    parser.node_count = node_count;
    parser.status = T39_FE_OK;
    for (i = 0u; i < (size_t)node_count; ++i) {
        const uint8_t *np = plan + (size_t)AR44_EXPR_PLAN_HEADER_BYTES +
                            i * (size_t)AR44_EXPR_PLAN_NODE_BYTES;
        FeNode *node = &parser.nodes[i];
        node->kind = np[AR44_NODE_OFF_KIND];
        node->op = np[AR44_NODE_OFF_OP];
        node->a = ar44_le32(np + AR44_NODE_OFF_A);
        node->b = ar44_le32(np + AR44_NODE_OFF_B);
        node->c = ar44_le32(np + AR44_NODE_OFF_C);
        node->off = ar44_le32(np + AR44_NODE_OFF_SRC);
        node->len = ar44_le32(np + AR44_NODE_OFF_LEN);
        node->number = ar44_load_double(np + AR44_NODE_OFF_NUMBER);
    }

    memset(&stmt, 0, sizeof(stmt));
    stmt.action = (FeAction)action;
    stmt.rhs = ar44_le32(plan + AR44_OFF_RHS);
    stmt.target_off = ar44_le32(plan + AR44_OFF_TARGET_OFF);
    stmt.target_len = ar44_le32(plan + AR44_OFF_TARGET_LEN);
    {
        uint32_t tn = ar44_le32(plan + AR44_OFF_RESERVED);
        stmt.target_node = tn == 0u ? UINT32_MAX : tn - 1u;
    }

    memset(&eval, 0, sizeof(eval));
    eval.host = host;
    eval.src = src;
    eval.nodes = parser.nodes;
    eval.node_count = parser.node_count;
    eval.cache_limit = host->cache_limit;
    if (eval.cache_limit == 0u ||
        eval.cache_limit > (uint32_t)T39_FE_CACHE_CAP)
        eval.cache_limit = (uint32_t)T39_FE_CACHE_CAP;
    eval.status = T39_FE_OK;
    t39_fe_value_init(&eval.pending.value);
    t39_fe_value_init(&value);

    if (!fe_plan_statement(&eval, &stmt, &value)) {
        res->fe.status = eval.status == T39_FE_OK
                             ? T39_FE_ERR_VALUE : eval.status;
        res->fe.error_pos = eval.error_pos;
        fe_publish(&parser, &eval, &res->fe);
        res->write_attempts = eval.write_calls;
        res->outcome = eval.write_calls != 0u
                           ? AR44_EXPR_OUTCOME_WRITE_FAILURE
                           : AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE;
        return res->outcome;
    }
    if (!fe_commit_pending(&eval)) {
        res->fe.status = eval.status;
        res->fe.error_pos = eval.error_pos;
        fe_publish(&parser, &eval, &res->fe);
        res->write_attempts = eval.write_calls;
        res->outcome = eval.write_calls != 0u
                           ? AR44_EXPR_OUTCOME_WRITE_FAILURE
                           : AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE;
        return res->outcome;
    }

    res->fe.status = T39_FE_OK;
    res->fe.error_pos = 0u;
    fe_copy_value(&res->fe.value, &value);
    fe_publish(&parser, &eval, &res->fe);
    res->write_attempts = eval.write_calls;
    res->outcome = AR44_EXPR_OUTCOME_OK;
    return res->outcome;
}

Ar44ExprOutcome ar44_expr_execute(const uint8_t *plan, size_t plan_len,
                                  const T39FeHost *host,
                                  Ar44ExprRunResult *out)
{
    Ar44ExprRunResult local;
    Ar44ExprRunResult *res = out != NULL ? out : &local;
    Ar44ExprPlanError perr;
    size_t bad = 0u;

    ar44_result_reset(res);
    perr = ar44_expr_plan_validate(plan, plan_len, &bad);
    if (perr != AR44_EXPR_PLAN_OK) {
        res->plan_error = perr;
        res->fe.status = T39_FE_ERR_ARGUMENT;
        res->fe.error_pos = bad;
        res->outcome = AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE;
        res->write_attempts = 0u;
        return res->outcome;
    }
    return ar44_execute_validated(plan, plan_len, host, res);
}

Ar44ExprOutcome ar44_expr_execute_checked(const uint8_t *plan, size_t plan_len,
                                          const char *src, size_t len,
                                          const T39FeHost *host,
                                          Ar44ExprRunResult *out)
{
    Ar44ExprRunResult local;
    Ar44ExprRunResult *res = out != NULL ? out : &local;
    Ar44ExprPlanError perr;
    size_t bad = 0u;

    ar44_result_reset(res);
    perr = ar44_expr_plan_validate(plan, plan_len, &bad);
    if (perr != AR44_EXPR_PLAN_OK) {
        res->plan_error = perr;
        res->fe.status = T39_FE_ERR_ARGUMENT;
        res->fe.error_pos = bad;
        res->outcome = AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE;
        res->write_attempts = 0u;
        return res->outcome;
    }
    if (!ar44_plan_identity_equal(plan, plan_len, src, len)) {
        res->plan_error = AR44_EXPR_PLAN_IDENTITY;
        res->fe.status = T39_FE_ERR_ARGUMENT;
        res->fe.error_pos = 0u;
        res->outcome = AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE;
        res->write_attempts = 0u;
        return res->outcome;
    }
    return ar44_execute_validated(plan, plan_len, host, res);
}

const char *ar44_expr_plan_error_name(Ar44ExprPlanError error)
{
    switch (error) {
    case AR44_EXPR_PLAN_OK: return "ok";
    case AR44_EXPR_PLAN_NULL: return "null";
    case AR44_EXPR_PLAN_TRUNCATED: return "truncated";
    case AR44_EXPR_PLAN_MAGIC: return "magic";
    case AR44_EXPR_PLAN_VERSION: return "version";
    case AR44_EXPR_PLAN_HEADER: return "header";
    case AR44_EXPR_PLAN_LENGTH: return "length";
    case AR44_EXPR_PLAN_LIMIT: return "limit";
    case AR44_EXPR_PLAN_CHECKSUM: return "checksum";
    case AR44_EXPR_PLAN_STATEMENT: return "statement";
    case AR44_EXPR_PLAN_NODE: return "node";
    case AR44_EXPR_PLAN_OPERAND: return "operand";
    case AR44_EXPR_PLAN_RANGE: return "range";
    case AR44_EXPR_PLAN_VALUE: return "value";
    case AR44_EXPR_PLAN_IDENTITY: return "identity";
    default: return "unknown";
    }
}

const char *ar44_expr_outcome_name(Ar44ExprOutcome outcome)
{
    switch (outcome) {
    case AR44_EXPR_OUTCOME_OK: return "ok";
    case AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE: return "precommit_failure";
    case AR44_EXPR_OUTCOME_WRITE_FAILURE: return "write_failure";
    default: return "unknown";
    }
}

#endif /* AR44_EXPR_IMPL_INCLUDED */
