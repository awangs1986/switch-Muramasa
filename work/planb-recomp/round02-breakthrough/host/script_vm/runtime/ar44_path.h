#ifndef AR44_PATH_H
#define AR44_PATH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pure C11 semantic dispatcher for the literal-vs-expression decision at
 * original 0x00438820 (b04_worker_script_eval), source of truth:
 * generated/startup_lifted.c:111068-111650.
 *
 * Original control flow reproduced here:
 *   - 0x0043883B reads src[0] (zero-extended byte) and calls
 *     0x004D223F b04_crt_char_type.  That CRT helper reads the low byte of
 *     the _pctype table entry and tests bit 4.  On the stock table this is
 *     the digit class, but the lifted function only tests "!= 0".  This
 *     dispatcher therefore takes the exact nonzero/nonzero result as an
 *     explicit argument instead of embedding a locale/CRT table.
 *   - If the CRT result is nonzero, or src[0] is one of '$', '#', '(',
 *     '+', '-', or the source starts with one of the exact, case-sensitive
 *     prefixes below, 0x00438820 takes the expression branch at 0x00438A0D:
 *       "Message("
 *       "Conquest("
 *       "Array("
 *       "AssocArray("
 *       "VariableValue("
 *       "LockVideo("
 *   - Every other NUL-terminated string takes the pure-literal branch at
 *     0x004389EE: if the explicit destination (EDI, initialized from EAX)
 *     is non-NULL, the original copies the source including its terminating
 *     NUL byte and returns 0; if EDI is NULL it skips the copy and returns 0.
 *     The original has no source/output bounds or overlap checks.
 *
 * Additional purity/boundary rules required by this dispatcher:
 *   - Source is bounded NUL-terminated bytes: src must be non-NULL,
 *     src_cap > 0, and a NUL must occur at some index < src_cap.  Bytes after
 *     that NUL are ignored.  A missing NUL is INVALID even when src[0] looks
 *     like an expression prefix.
 *   - out128 is optional.  When non-NULL it must address 128 writable bytes.
 *     It is written only for a valid pure literal, and then only the literal
 *     bytes plus its NUL (never padded or truncated).  Expression, invalid,
 *     unterminated, oversize and overlap calls leave out128 untouched.
 *   - When out128 is non-NULL, a pure literal whose source length exceeds
 *     127 bytes (128 including NUL) is rejected as oversize rather than
 *     truncated.  When out128 is NULL no copy is attempted, matching the
 *     original EDI==0 skip; no output size or overlap check applies.
 *   - When out128 is non-NULL and pure-literal bytes would be copied, the
 *     source and output byte ranges must not overlap.  Any overlap is
 *     rejected before the first output write.
 *   - The dispatcher has no guest memory, callbacks, allocation, mutable
 *     global state, CRT calls or side effects.  It never calls
 *     0x00438D10 / b04_worker_script_exec.
 *
 * Integration invariants to preserve before connecting this dispatcher to
 * b04_worker_cmd_47AF90 (original 0x0047AF90):
 *   - In 47AF90 the source is the 0x80-byte local buffer at [frame+0x10] and
 *     the explicit destination passed in EAX is the separate 0x80-byte local
 *     buffer at [frame+0x90].  Caller stack argument 0 is opaque (ctx/ebp)
 *     and stack argument 1 is the source pointer; 0x00438820 saves EAX into
 *     EDI as the optional output/workspace pointer.
 *   - A literal result must be copied completely (length + NUL <= 128) into
 *     that destination before returning 0; rejecting overlong or overlapping
 *     literals is mandatory to avoid the original unbounded strcpy overflow
 *     and source corruption.
 *   - An expression result must fall back to the lifted 0x00438820 path.
 *     That branch selects the explicit EAX destination when non-NULL, or the
 *     function's local 0x400-byte frame buffer at 0x00438A11 when EAX==0,
 *     and calls 0x00438D10 with (arg0, &arg1) and the destination in EDI.
 *     It performs guest reads/writes and evaluator effects; the dispatcher
 *     must never emulate or skip those effects.
 *   - After 0x00438820 returns to 47AF90 (0x0047B0B0), the caller clears the
 *     source buffer and then passes the output buffer (frame+0x90) in EAX to
 *     b04_script_path at 0x00462600 (0x0047B0C1).  The output must therefore
 *     be a NUL-terminated path readable within 128 bytes.  script_path reads
 *     that path; leading '#' and '$' select its record tables and may enter
 *     save/scan side effects, while other first bytes miss without those
 *     table paths.
 *   - After script_path returns, 47AF90 uses the value as follows: if EAX==0,
 *     0x0047B0E0 copies the output buffer directly into the source buffer up
 *     to and including NUL; if EAX!=0, 0x0047B0F4 copies the NUL-terminated
 *     string at EAX+0x98 into the source buffer.  The exact output bytes/NUL,
 *     the script_path return value and the 0x438820 return/stack behavior
 *     must all be preserved when hooking.
 *   - The other observed caller at 0x00462B34 (b04_texture_load) passes
 *     arg0=0, a source beginning with '#' and EAX=0 (no output), only after
 *     checking source[1..2] is "ev" or "bg".  The '#' makes that call an
 *     expression dispatch and it must not write through a NULL output.
 *
 * No live hook is installed by this header; it is an offline semantic core.
 */

enum {
    AR44_PATH_OUTPUT_CAP = 128,
    AR44_PATH_LITERAL_MAX = 127 /* bytes before NUL; + NUL == 128 */
};

typedef enum Ar44PathKind {
    AR44_PATH_INVALID = 0,
    AR44_PATH_EXPRESSION = 1,
    AR44_PATH_PURE_LITERAL = 2
} Ar44PathKind;

typedef enum Ar44PathReason {
    AR44_PATH_REASON_OK = 0,
    AR44_PATH_REASON_NULL_SOURCE,
    AR44_PATH_REASON_ZERO_CAPACITY,
    AR44_PATH_REASON_UNTERMINATED,
    AR44_PATH_REASON_OVERSIZE,
    AR44_PATH_REASON_OVERLAP
} Ar44PathReason;

typedef struct Ar44PathDecision {
    Ar44PathKind kind;
    Ar44PathReason reason;
    size_t length; /* bytes before NUL when scanned; 0 before scan failure */
} Ar44PathDecision;

static inline const char *ar44_path_kind_name(Ar44PathKind kind)
{
    switch (kind) {
    case AR44_PATH_INVALID: return "invalid";
    case AR44_PATH_EXPRESSION: return "expression";
    case AR44_PATH_PURE_LITERAL: return "pure_literal";
    default: return "unknown";
    }
}

static inline const char *ar44_path_reason_name(Ar44PathReason reason)
{
    switch (reason) {
    case AR44_PATH_REASON_OK: return "ok";
    case AR44_PATH_REASON_NULL_SOURCE: return "null_source";
    case AR44_PATH_REASON_ZERO_CAPACITY: return "zero_capacity";
    case AR44_PATH_REASON_UNTERMINATED: return "unterminated";
    case AR44_PATH_REASON_OVERSIZE: return "oversize";
    case AR44_PATH_REASON_OVERLAP: return "overlap";
    default: return "unknown";
    }
}

static inline int ar44_path_has_prefix(const uint8_t *src, size_t len,
                                       const char *prefix, size_t prefix_len)
{
    size_t i;

    if (len < prefix_len)
        return 0;
    for (i = 0u; i < prefix_len; ++i) {
        if (src[i] != (uint8_t)prefix[i])
            return 0;
    }
    return 1;
}

static inline int ar44_path_is_expression(const uint8_t *src, size_t len,
                                          int crt_first_classified)
{
    uint8_t first;

    if (crt_first_classified != 0)
        return 1;
    if (len == 0u)
        return 0;

    first = src[0];
    if (first == (uint8_t)'$' || first == (uint8_t)'#' ||
        first == (uint8_t)'(' || first == (uint8_t)'+' ||
        first == (uint8_t)'-')
        return 1;

    if (ar44_path_has_prefix(src, len, "Message(", 8u))
        return 1;
    if (ar44_path_has_prefix(src, len, "Conquest(", 9u))
        return 1;
    if (ar44_path_has_prefix(src, len, "Array(", 6u))
        return 1;
    if (ar44_path_has_prefix(src, len, "AssocArray(", 11u))
        return 1;
    if (ar44_path_has_prefix(src, len, "VariableValue(", 14u))
        return 1;
    if (ar44_path_has_prefix(src, len, "LockVideo(", 10u))
        return 1;
    return 0;
}

/* Overflow-safe half-open interval overlap test using unsigned addresses. */
static inline int ar44_path_ranges_overlap(const uint8_t *a, size_t a_len,
                                           const uint8_t *b, size_t b_len)
{
    uintptr_t ap = (uintptr_t)a;
    uintptr_t bp = (uintptr_t)b;

    if (ap <= bp)
        return (uintptr_t)(bp - ap) < (uintptr_t)a_len;
    return (uintptr_t)(ap - bp) < (uintptr_t)b_len;
}

static inline Ar44PathDecision ar44_path_dispatch(const uint8_t *src,
                                                  size_t src_cap,
                                                  int crt_first_classified,
                                                  uint8_t *out128)
{
    Ar44PathDecision result;
    size_t len = 0u;
    size_t i;
    size_t copy_len;

    result.kind = AR44_PATH_INVALID;
    result.reason = AR44_PATH_REASON_OK;
    result.length = 0u;

    if (src == NULL) {
        result.reason = AR44_PATH_REASON_NULL_SOURCE;
        return result;
    }
    if (src_cap == 0u) {
        result.reason = AR44_PATH_REASON_ZERO_CAPACITY;
        return result;
    }

    for (i = 0u; i < src_cap; ++i) {
        if (src[i] == 0u) {
            len = i;
            break;
        }
    }
    if (i == src_cap) {
        result.reason = AR44_PATH_REASON_UNTERMINATED;
        return result;
    }
    result.length = len;

    if (ar44_path_is_expression(src, len, crt_first_classified)) {
        result.kind = AR44_PATH_EXPRESSION;
        return result;
    }

    if (out128 != NULL) {
        if (len > (size_t)AR44_PATH_LITERAL_MAX) {
            result.reason = AR44_PATH_REASON_OVERSIZE;
            return result;
        }
        copy_len = len + 1u; /* include terminating NUL */
        if (ar44_path_ranges_overlap(src, copy_len, out128, copy_len)) {
            result.reason = AR44_PATH_REASON_OVERLAP;
            return result;
        }
        for (i = 0u; i < copy_len; ++i)
            out128[i] = src[i];
    }

    result.kind = AR44_PATH_PURE_LITERAL;
    return result;
}

#ifdef __cplusplus
}
#endif

#endif /* AR44_PATH_H */
