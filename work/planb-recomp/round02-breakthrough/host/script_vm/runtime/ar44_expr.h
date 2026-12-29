#ifndef AR44_EXPR_H
#define AR44_EXPR_H

#include "t39_fast_eval.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Standalone offline compiler and validated reusable runtime for the T39
 * expression language implemented in t39_fast_eval.c.
 *
 * A compiled plan is an immutable, relocatable byte record.  It contains no
 * pointers, host state, runtime values or callback results.  Execution
 * validates the complete record, decodes the stored nodes (without parsing
 * the expression source), and runs them against a fresh T39FeHost call state.
 *
 * Serialized plan format (all integers little-endian):
 *   header, 56 bytes:
 *      0  magic "EX44" (u32 0x34345845)
 *      4  version (AR44_EXPR_FORMAT_VERSION)
 *      8  header_size (AR44_EXPR_PLAN_HEADER_BYTES)
 *     12  total_len
 *     16  flags (0)
 *     20  node_count
 *     24  source_len
 *     28  statement action
 *     32  statement rhs node
 *     36  statement target source offset
 *     40  statement target length
 *     44  reserved (0)
 *     48  FNV-1a 64 checksum over all bytes except [48, 56)
 *   node_count nodes, 32 bytes each:
 *      0  kind (u8)
 *      1  op (u8)
 *      2  reserved (u16, zero)
 *      4  a (u32)
 *      8  b (u32)
 *     12  c (u32)
 *     16  off (u32)
 *     20  len (u32)
 *     24  double IEEE-754 bits (u64)
 *   source_len raw input source bytes
 *
 * The raw source bytes are retained for exact full-byte input identity and
 * for the evaluator's source-relative literal/name offsets.
 */

enum {
    AR44_EXPR_FORMAT_VERSION = 1,
    AR44_EXPR_PLAN_HEADER_BYTES = 56,
    AR44_EXPR_PLAN_NODE_BYTES = 32,
    AR44_EXPR_PLAN_MAX_BYTES =
        AR44_EXPR_PLAN_HEADER_BYTES +
        T39_FE_NODE_CAP * AR44_EXPR_PLAN_NODE_BYTES +
        T39_FE_INPUT_CAP
};

typedef enum Ar44ExprPlanError {
    AR44_EXPR_PLAN_OK = 0,
    AR44_EXPR_PLAN_NULL,
    AR44_EXPR_PLAN_TRUNCATED,
    AR44_EXPR_PLAN_MAGIC,
    AR44_EXPR_PLAN_VERSION,
    AR44_EXPR_PLAN_HEADER,
    AR44_EXPR_PLAN_LENGTH,
    AR44_EXPR_PLAN_LIMIT,
    AR44_EXPR_PLAN_CHECKSUM,
    AR44_EXPR_PLAN_STATEMENT,
    AR44_EXPR_PLAN_NODE,
    AR44_EXPR_PLAN_OPERAND,
    AR44_EXPR_PLAN_RANGE,
    AR44_EXPR_PLAN_VALUE,
    AR44_EXPR_PLAN_IDENTITY
} Ar44ExprPlanError;

typedef enum Ar44ExprOutcome {
    AR44_EXPR_OUTCOME_OK = 0,
    AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE = 1,
    AR44_EXPR_OUTCOME_WRITE_FAILURE = 2
} Ar44ExprOutcome;

typedef struct Ar44ExprCompileResult {
    T39FeStatus status;
    size_t error_pos;
    uint32_t nodes;
    size_t plan_len;
} Ar44ExprCompileResult;

typedef struct Ar44ExprRunResult {
    Ar44ExprOutcome outcome;
    Ar44ExprPlanError plan_error;
    T39FeResult fe;
    uint32_t write_attempts;
} Ar44ExprRunResult;

/*
 * Parse src/len and serialize an immutable plan into plan_out.  Source and
 * parser limits are exactly those of t39_fe_eval.  Returns T39_FE_OK on
 * success.  On failure plan_out is cleared and plan_len is zero.  plan_cap
 * should be at least AR44_EXPR_PLAN_MAX_BYTES for every valid input.
 */
T39FeStatus ar44_expr_compile(const char *src, size_t len,
                              uint8_t *plan_out, size_t plan_cap,
                              Ar44ExprCompileResult *out);

/*
 * Validate a serialized plan record.  Checks the header, exact size, all
 * statement/node fields and operand indices, source ranges and token/string
 * representations, and the checksum.  Never touches a host or executes code.
 * Returns AR44_EXPR_PLAN_OK on success.  out_bad_offset is optional.
 */
Ar44ExprPlanError ar44_expr_plan_validate(const uint8_t *plan, size_t plan_len,
                                          size_t *out_bad_offset);

/*
 * Full-byte comparison of the plan's retained input identity against src/len.
 * Returns 1 only when the plan is valid and every source byte matches.
 */
int ar44_expr_plan_matches(const uint8_t *plan, size_t plan_len,
                           const char *src, size_t len);

/*
 * Execute a precompiled plan against host.  The plan is validated before any
 * host callback can run.  The evaluator state (including its local variable
 * cache) is created fresh for every call.  A plan contains at most one pending
 * write; when present it is attempted exactly once.
 *
 * On success outcome is AR44_EXPR_OUTCOME_OK.  A failure before the single
 * write callback (including corrupt plans, host read failures, type/value
 * errors or short-circuit errors) is AR44_EXPR_OUTCOME_PRECOMMIT_FAILURE with
 * write_attempts == 0.  If the write callback itself is invoked and returns
 * failure, outcome is AR44_EXPR_OUTCOME_WRITE_FAILURE, write_attempts == 1,
 * fe.status == T39_FE_ERR_WRITE; it is never retried.
 */
Ar44ExprOutcome ar44_expr_execute(const uint8_t *plan, size_t plan_len,
                                  const T39FeHost *host,
                                  Ar44ExprRunResult *out);

/*
 * Same as ar44_expr_execute, but additionally requires the plan's embedded
 * source identity to equal src/len byte-for-byte before any host callback.
 * A mismatch is a pre-commit failure with plan_error == AR44_EXPR_PLAN_IDENTITY.
 */
Ar44ExprOutcome ar44_expr_execute_checked(const uint8_t *plan, size_t plan_len,
                                          const char *src, size_t len,
                                          const T39FeHost *host,
                                          Ar44ExprRunResult *out);

const char *ar44_expr_plan_error_name(Ar44ExprPlanError error);
const char *ar44_expr_outcome_name(Ar44ExprOutcome outcome);

#ifdef __cplusplus
}
#endif

#endif /* AR44_EXPR_H */
