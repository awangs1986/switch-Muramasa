#ifndef B04_T39_AR52_DISPATCH_H
#define B04_T39_AR52_DISPATCH_H

#include <stddef.h>
#include <stdint.h>

/* The guest CPU header defines a bare `eax` register macro; keep this
 * module's public result field name intact inside probe translation units. */
#if defined(eax)
#pragma push_macro("eax")
#undef eax
#define T39_AR52_HAD_EAX_MACRO 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
 * AR52 Task p4: standalone pure-C11, zero-heap, no-global-state native
 * dispatch helpers for the remaining thread-3 script/engine seams.
 *
 * Everything in this module is opt-in behind B04_T39_FAST_EVAL: every public
 * entry point requires cfg->b04_t39_fast_eval != 0 and otherwise rejects with
 * T39_AR52_DISABLED without reading or writing guest memory or calling any
 * engine callback.  The caller mirrors the existing global fast-eval switch
 * (B04_T39_FAST_EVAL / b04-t39-fast-eval.txt) into that field.
 *
 * This file deliberately does not include or modify startup_lifted.c,
 * b04_probe.c, t39_fast_eval.{h,c}, or t39_real_bridge.inc.  It is a clean
 * module that can be wired alongside p2/p3 changes by passing the existing
 * guest-memory callbacks and an engine-interface table.
 *
 * =====================================================================
 * 1. Exact 0x462B42 / #<basename>=TRUE proof from startup_lifted.c
 * =====================================================================
 *
 * b04_texture_load (generated/startup_lifted.c:175174-175620,
 * original 0x00462990-0x00462B5E):
 *   - Prologue (0x462990..0x4629ED) rejects NULL, empty, or paths whose
 *     strlen is <= 5 (loc_004629DF checks (last - start) <= 4).
 *   - Extension trim (0x4629FA..0x462A64): if byte[len-4] == '.', the
 *     final three bytes are checked independently case-insensitively for
 *     JPG, PNG, or BMP (J/j G/g etc).  On a match the effective end pointer
 *     becomes the '.' position (last - 3).  Otherwise it stays at the last
 *     character.  NOTE: the lifted code then computes length as
 *     effective_end - basename_start, so recognized extensions drop
 *     ".ext" while an unrecognized/missing extension includes every byte
 *     except the final character.  We reproduce that exact behavior.
 *   - Slash scan (0x462A67..0x462A8F): only the ASCII '/' byte is tested;
 *     the basename starts after the last '/' at or before the effective
 *     end pointer, or at the original path start when no such slash exists.
 *   - Source construction (0x462A92..0x462B11): a zeroed 0x104-byte
 *     stack buffer receives '#' + basename + "=TRUE" (including the NUL
 *     terminator of "=TRUE" via the rep movsd/movsb copy at 0x462AFC).
 *   - Only when basename[0..1] is exactly lowercase "ev" or "bg" does the
 *     function reach (0x462B34..0x462B42) the call to 0x00438820 with
 *     stack arg0 = 0, arg1 = the constructed source string, and EAX = 0.
 *     The return value of 0x00438820 is ignored; the caller returns 1 on
 *     that branch (0x462B45) and 0 on all earlier exits.
 *
 * 0x00438820 (b04_worker_script_eval, 111062-111655) sees first byte '#'
 * at 0x43886B..0x438A2A, treats it as an expression, makes EDI point to
 * its 0x400-byte workspace buffer when EAX==0, and tail-invokes
 * 0x00438D10(arg0=0, &source_ptr, workspace) at 0x438A15.
 *
 * 0x00438D10 assignment path (0x438E18..0x438E99):
 *   - For a single '=' (0x438E21..0x438E37) it copies the parsed LHS
 *     variable name (produced by parse_value into the EDI workspace) to
 *     its local 0x400-byte buffer and advances the source pointer.
 *   - It parses the RHS literal "TRUE" as double 1.0 and stores that
 *     double at frame+0x10.
 *   - It calls 0x00462390 with the LHS name at 0x438E8C.  For a simple
 *     '#' or '$' name without '/' or '[', 0x00462390 reaches its list scan
 *     (0x462546..0x4625F8; the lifted wrapper also contains the tail copy):
 *       * Table base is the singleton pointer at guest VA 0x005DCF9C.
 *         '#' rows start at +0x000000, count 0x2000.
 *         '$' rows start at +0xA30000, count 0x2800.
 *       * Row stride is 0x518 bytes.
 *       * uint32 path hash at +0x08 is the unsigned byte sum of the full
 *         NUL-terminated path (0x00414A20; includes the '#'/'$' sigil).
 *       * uint32 used flag at +0x04; zero means first-free slot.
 *       * type byte at +0x00 (0/1/2), IEEE-754 double at +0x10,
 *         NUL-terminated path at +0x18 (0x80-byte field), NUL-terminated
 *         string value at +0x98 (0x400-byte field), tail at +0x498 (0x80).
 *       * Scan order is linear 0..count-1.  At each used row the hash is
 *         compared first (0x462560), then exact path compare at +0x18
 *         (0x462569..0x462574); a match returns that row.  At the first
 *         unused row (0x462578) the row is zeroed (0x4625AE..0x4625BB),
 *         used=1, hash stored, path copied, and that row is returned.
 *         A table with no match and no free row returns 0.
 *   - 0x00438E99 calls 0x00462600 with the parsed RHS text ("TRUE").  That
 *     lookup rejects non-'#'/'$' inputs immediately (0x46271A), so the
 *     TRUE literal takes the branch at 0x438EFC.
 *   - 0x438F1F..0x438F45 matches T/t R/r U/u E/e followed by NUL and jumps
 *     to 0x4390A8.  (FALSE has its own match at 0x438F68..0x438F9B.)
 *   - At 0x4390A8, if the existing row has type == 1 (string), the helper
 *     zeroes the 0x400-byte string field and copies "TRUE" into it.  If
 *     type != 1 it jumps to 0x438EED: type=2, double=1.0.
 *   - After the type==1 copy, 0x4390E3 compares the parsed RHS double
 *     (1.0) against 0.0.  Nonzero takes loc_004390F7, which ALWAYS writes
 *     type=2 and double=1.0 (keeping the "TRUE" bytes just written in the
 *     string field).  Zero (FALSE) jumps to 0x4390FF and leaves the
 *     pre-existing string type/value alone.
 *   - Therefore the exact final record state for "#<basename>=TRUE" is:
 *       type = 2, double = 1.0;
 *       if the row was newly created: all 0x518 bytes zero first, then
 *         used=1, hash, path; string field remains all zero;
 *       if the row existed with type 0 or 2: string field untouched;
 *       if the row existed with type 1: string field zeroed then "TRUE"
 *         (NUL at +4 from the zeroing) and left with type=2/double=1.0.
 *   - After the write, 0x439101..0x43914F checks path bytes [1..7] for
 *     "SYSTEM_" and calls 0x0047CD70 (worker_script_scene).  That extra
 *     side effect is not reproduced here; names beginning with that
 *     prefix are rejected fail-closed.
 *
 * Fail-closed boundaries implemented below:
 *   - opt-in disabled, NULL arguments/callbacks, invalid record type > 2,
 *     row/table/global unmapped, read-only target range, singleton==0
 *     (0x00463550 allocation would run), table full, malformed row path
 *     without NUL inside the 0x80 field, path containing '/' or '['
 *     (0x00462390/0x00462600 side-effect branches), path containing '=',
 *     ';', '$', '#', '@', quotes/brackets/whitespace in the basename
 *     source (would change 0x438D10 parsing), non-ev/bg basenames, names
 *     longer than 0x7F bytes, and any write range rejected before the
 *     first write is issued.
 *
 * =====================================================================
 * 2. Engine-interface dispatch for tid-3 builtins
 * =====================================================================
 *
 * The lifted value evaluator (0x0043A780, generated/startup_lifted.c
 * 91392-105137) recognizes the exact case-sensitive prefixes:
 *   "Conquest("   at 0x0043C451
 *   "Array("      at 0x0043D0E1
 *   "AssocArray(" at 0x0043D3C2
 * Those three engine-backed builtins are the remaining thread-3 function-
 * call misses after p2/p3.  This module does not duplicate their large
 * engine-mutating bodies; it provides a fail-closed dispatcher that:
 *   - runs only when cfg->b04_t39_fast_eval != 0;
 *   - recognizes only the exact prefixes above, trims outer whitespace,
 *     and requires one balanced top-level call consuming the whole input;
 *   - splits top-level commas outside double-quoted strings and balanced
 *     [] index expressions, preserving exact trimmed argument byte spans
 *     (no decoding, no recursion, no nested calls, no empty arguments);
 *   - calls the matching host-supplied engine-interface callback in
 *     T39Ar52EngineOps exactly once, passing the whole validated call and
 *     argument spans, and propagates only the callback's typed result;
 *   - returns 0 without any callback when opt-in is off, the builtin is
 *     unknown/case-mismatched, the syntax is malformed/truncated, a limit
 *     is exceeded, the handler is missing, or the handler declines.
 */

enum {
    T39_AR52_SINGLETON_VA = 0x005DCF9Cu,
    T39_AR52_DOLLAR_TABLE_OFFSET = 0xA30000u,
    T39_AR52_HASH_COUNT = 0x2000u,
    T39_AR52_DOLLAR_COUNT = 0x2800u,
    T39_AR52_RECORD_STRIDE = 0x518u,
    T39_AR52_RECORD_USED_OFFSET = 0x04u,
    T39_AR52_RECORD_HASH_OFFSET = 0x08u,
    T39_AR52_RECORD_VALUE_OFFSET = 0x10u,
    T39_AR52_RECORD_NAME_OFFSET = 0x18u,
    T39_AR52_RECORD_NAME_CAP = 0x80u,
    T39_AR52_RECORD_NAME_MAX = 0x7Fu,
    T39_AR52_RECORD_STRING_OFFSET = 0x98u,
    T39_AR52_RECORD_STRING_CAP = 0x400u,
    T39_AR52_RECORD_TAIL_OFFSET = 0x498u,
    T39_AR52_RECORD_TAIL_CAP = 0x80u,
    T39_AR52_SOURCE_CAP = T39_AR52_RECORD_NAME_CAP + 8u,
    T39_AR52_PATH_CAP = 1024u,
    T39_AR52_CALL_INPUT_CAP = 2048u,
    T39_AR52_ARG_SLICE_CAP = 512u,
    T39_AR52_MAX_ARGS = 16u
};

typedef enum T39Ar52Status {
    T39_AR52_OK = 0,
    T39_AR52_DISABLED,
    T39_AR52_ERR_ARGUMENT,
    T39_AR52_ERR_PRECONDITION,
    T39_AR52_ERR_UNMAPPED,
    T39_AR52_ERR_READONLY,
    T39_AR52_ERR_TABLE_UNINITIALIZED,
    T39_AR52_ERR_TABLE_FULL,
    T39_AR52_ERR_OVERFLOW,
    T39_AR52_ERR_RECORD,
    T39_AR52_ERR_UNSUPPORTED,
    T39_AR52_ERR_SYNTAX,
    T39_AR52_ERR_LIMIT,
    T39_AR52_ERR_NO_HANDLER,
    T39_AR52_ERR_DECLINED,
    T39_AR52_ERR_NOT_MATCH
} T39Ar52Status;

typedef struct T39Ar52Config {
    /* Mirror of the existing B04_T39_FAST_EVAL switch. 0 = disabled. */
    int b04_t39_fast_eval;
} T39Ar52Config;

/*
 * Guest-memory adapter.  All callbacks are required by the flag helpers.
 * range_ok/range_writable must verify the entire [va, va+size) range and
 * reject 32-bit wraparound; read/write callbacks are only invoked after an
 * accepted range check.  read32/write32 operate on little-endian values.
 * The dispatcher never reads or writes guest memory; these callbacks are
 * only used by the three flag-record helpers.
 */
typedef struct T39Ar52Memory {
    void *ctx;
    int (*range_ok)(void *ctx, uint32_t va, uint32_t size);
    int (*range_writable)(void *ctx, uint32_t va, uint32_t size);
    uint8_t (*read8)(void *ctx, uint32_t va);
    uint32_t (*read32)(void *ctx, uint32_t va);
    void (*write8)(void *ctx, uint32_t va, uint8_t value);
    void (*write32)(void *ctx, uint32_t va, uint32_t value);
} T39Ar52Memory;

typedef struct T39Ar52FlagResult {
    T39Ar52Status status;
    uint32_t record_va;
    uint32_t record_index;
    uint32_t hash;
    uint32_t name_len;
    uint32_t source_len;
    uint8_t previous_type;
    uint8_t final_type;
    uint8_t created;
    uint8_t string_updated;
    char name[T39_AR52_RECORD_NAME_CAP];
    char source_text[T39_AR52_SOURCE_CAP];
} T39Ar52FlagResult;

const char *t39_ar52_status_name(T39Ar52Status status);

/* Exact 0x00414A20 byte-sum hash over len bytes (unsigned 32-bit wrap). */
uint32_t t39_ar52_record_hash(const uint8_t *name, size_t name_len);

/*
 * Exact native equivalent of evaluating "#<name_without_hash>=TRUE" against
 * the '#' engine variable table.  `name` includes the leading '#' (for
 * example "#ev001") and must be 2..127 bytes with no NUL, '/', '[', or the
 * "#SYSTEM_" prefix (the latter would call 0x47CD70).  Missing rows are
 * created at the first unused slot exactly like 0x00462390; existing rows
 * are updated exactly like the TRUE path of 0x00438D10 described above.
 * Returns 1 and fills *out with status OK on success; returns 0 with a
 * fail-closed status otherwise.  No guest write is issued unless every
 * required read/write range was validated first.
 */
int t39_ar52_set_flag_true(const T39Ar52Config *cfg, const T39Ar52Memory *mem,
                           const uint8_t *name, size_t name_len,
                           T39Ar52FlagResult *out);

/*
 * Direct replacement for the 0x00462B42 call to 0x00438820:
 *   ctx_va must be 0 (0x462B34 push of 0)
 *   out_va must be 0 (EAX=0 explicit destination)
 *   src/src_len is the exact NUL-free source constructed by b04_texture_load
 *     and must be exactly "#<basename>=TRUE" where basename begins with
 *     lowercase "ev" or "bg" and consists only of safe identifier bytes.
 * Returns 1 when the record was updated natively; 0 means the caller must
 * run the original 0x00438820 path (no partial writes were made).
 */
int t39_ar52_eval_462b42(const T39Ar52Config *cfg, const T39Ar52Memory *mem,
                         uint32_t ctx_va, uint32_t out_va,
                         const uint8_t *src, size_t src_len,
                         T39Ar52FlagResult *out);

/*
 * Apply b04_texture_load's exact 0x462990..0x462B2D path processing
 * (length > 5, JPG/PNG/BMP case-insensitive 3-letter extension trim,
 * ASCII '/' basename scan, '#' + basename + "=TRUE" source, lowercase
 * "ev"/"bg" guard) and then perform the exact flag-true update above.
 * path/path_len is the NUL-free raw texture path bytes.  Returns 1 when
 * the update was performed; 0 on any rejected precondition (including
 * paths that b04_texture_load itself would not pass to 0x438820).
 */
int t39_ar52_texture_flag_true_from_path(const T39Ar52Config *cfg,
                                         const T39Ar52Memory *mem,
                                         const uint8_t *path, size_t path_len,
                                         T39Ar52FlagResult *out);

/* ---- Engine-interface dispatch for tid-3 builtins ---- */

typedef enum T39Ar52Builtin {
    T39_AR52_BUILTIN_NONE = 0,
    T39_AR52_BUILTIN_CONQUEST = 1,
    T39_AR52_BUILTIN_ARRAY = 2,
    T39_AR52_BUILTIN_ASSOC_ARRAY = 3,
    T39_AR52_BUILTIN_COUNT = 4
} T39Ar52Builtin;

const char *t39_ar52_builtin_name(T39Ar52Builtin builtin);

/* Case-insensitive exact TRUE/FALSE recognizer used by the Array/AssocArray
 * recall paths. Returns 1 and sets *out_value (1/0) when matched. */
int t39_ar52_text_is_bool(const char *text, size_t len, int *out_value);

/* Resolve a bracketed associative key (the 0x00462870 lookup used by
 * b04_save_file_scan at 0x00438B6D). prefix is the current base path, key is
 * the decoded bracket string, and out receives the matched record's exact
 * stored path (record+0x18). Returns 1 only on exact match with out bounded. */
typedef int (*T39Ar52PathResolveFn)(void *ctx, const char *prefix,
                                    size_t prefix_len, const char *key,
                                    size_t key_len, char *out, size_t cap,
                                    size_t *out_len);

/* Canonicalize only the lookup-free subset (plain path components and
 * non-negative decimal [index] brackets). Bracketed string/identifier keys
 * return 0 here: they must never be guessed as literal path components. */
int t39_ar52_canon_path_arg(const char *text, size_t len, char *out,
                            size_t cap, size_t *out_len);

/* Full fail-closed equivalent of b04_save_file_scan for Array/AssocArray
 * bases: numeric [index] brackets append a canonical decimal component, while
 * quoted or bare-identifier string keys are resolved through resolve() to the
 * existing record path. Any unresolved key, variable bracket expression or
 * non-canonical resolver output returns 0 so the caller falls back to the
 * original lifted body before any write. */
int t39_ar52_resolve_path_arg(const char *text, size_t len, char *out,
                              size_t cap, size_t *out_len,
                              T39Ar52PathResolveFn resolve, void *ctx);

typedef struct T39Ar52Arg {
    const char *text;   /* trimmed argument bytes; not NUL-terminated */
    size_t len;
    size_t offset;      /* byte offset from T39Ar52Call.source */
} T39Ar52Arg;

typedef struct T39Ar52Call {
    T39Ar52Builtin builtin;
    const char *name;   /* points into source, e.g. "Conquest" */
    size_t name_len;
    const char *source; /* outer-whitespace-trimmed full call text */
    size_t source_len;
    const T39Ar52Arg *args;
    uint32_t argc;
} T39Ar52Call;

typedef struct T39Ar52BuiltinResult {
    T39Ar52Status status;
    T39Ar52Builtin builtin;
    uint32_t argc;
    uint32_t eax;       /* exact EAX result to report to the script VM */
    int has_number;     /* nonzero when number is meaningful */
    double number;
} T39Ar52BuiltinResult;

void t39_ar52_result_set(T39Ar52BuiltinResult *out, uint32_t eax_value,
                         int has_number, double number);
uint32_t t39_ar52_result_get_eax(const T39Ar52BuiltinResult *in);

/*
 * Engine-interface callback.  It is invoked only after the whole call has
 * been validated.  Return nonzero when the native engine-interface path
 * handled the call (set eax/has_number/number in *out); return 0 to
 * decline.  A declining callback must not leave partial script-visible
 * mutations, so the original lifted body can run unchanged.
 */
typedef int (*T39Ar52BuiltinHandler)(void *ctx, const T39Ar52Call *call,
                                     T39Ar52BuiltinResult *out);

typedef struct T39Ar52EngineOps {
    void *ctx;
    T39Ar52BuiltinHandler conquest;
    T39Ar52BuiltinHandler array;
    T39Ar52BuiltinHandler assoc_array;
} T39Ar52EngineOps;

typedef struct T39Ar52DispatchStats {
    uint32_t attempted;
    uint32_t handled;
    uint32_t declined;
    uint32_t per_builtin_attempted[T39_AR52_BUILTIN_COUNT];
    uint32_t per_builtin_handled[T39_AR52_BUILTIN_COUNT];
} T39Ar52DispatchStats;

/*
 * Recognize and dispatch one Conquest/Array/AssocArray call.
 * src/src_len is the NUL-free statement slice (outer ASCII whitespace is
 * allowed).  Returns 1 only when the matching handler returned nonzero;
 * *out then has status OK and the handler's eax/has_number/number.  Any
 * miss, disabled gate, syntax/limit issue, missing handler or decline
 * returns 0 and leaves *out->status with the specific fail-closed reason.
 * If stats != NULL and the gate is enabled, attempted/declined/handled and
 * per-builtin counters are updated monotonically.
 */
int t39_ar52_dispatch_engine_call(const T39Ar52Config *cfg,
                                  const T39Ar52EngineOps *ops,
                                  const char *src, size_t src_len,
                                  T39Ar52BuiltinResult *out,
                                  T39Ar52DispatchStats *stats);

/* Explicit typed entry points: same contract, and require the corresponding
 * exact builtin prefix (a different builtin is T39_AR52_ERR_NOT_MATCH). */
int t39_ar52_dispatch_conquest(const T39Ar52Config *cfg,
                               const T39Ar52EngineOps *ops,
                               const char *src, size_t src_len,
                               T39Ar52BuiltinResult *out);
int t39_ar52_dispatch_array(const T39Ar52Config *cfg,
                            const T39Ar52EngineOps *ops,
                            const char *src, size_t src_len,
                            T39Ar52BuiltinResult *out);
int t39_ar52_dispatch_assoc_array(const T39Ar52Config *cfg,
                                  const T39Ar52EngineOps *ops,
                                  const char *src, size_t src_len,
                                  T39Ar52BuiltinResult *out);

#ifdef __cplusplus
}
#endif

#if defined(T39_AR52_HAD_EAX_MACRO)
#pragma pop_macro("eax")
#undef T39_AR52_HAD_EAX_MACRO
#endif

#endif /* B04_T39_AR52_DISPATCH_H */
