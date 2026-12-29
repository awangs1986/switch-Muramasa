#ifndef B04_T39_FAST_EVAL_H
#define B04_T39_FAST_EVAL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Standalone pure-C11 NSS expression/statement evaluator for 0x00438820.
 *
 * Design properties:
 * - Zero heap allocation and no global mutable state.
 * - Parse + read-only evaluation plan run to completion BEFORE any host write
 *   callback is invoked. Unsupported syntax, function calls, type errors,
 *   division by zero, numeric overflow and exhausted limits return 0 without
 *   calling set_num/set_str/copy_var.
 * - A single statement performs at most one host write (or no write for a
 *   pure expression). Variable-to-variable assignment uses copy_var so the
 *   host can preserve its native representation.
 * - Variable lookup uses a bounded per-call cache (T39_FE_CACHE_CAP entries)
 *   with optional host cache_get/cache_put hooks.
 *
 * Supported statements/expressions:
 *   $x = expr, $x += expr, $x -= expr, $x *= expr, $x /= expr
 *   ++$x, --$x, $x++, $x--
 *   numeric / true / false / quoted-string literals
 *   variable copy ($dst = $src)
 *   + - * / %  (unary + and - as well)
 *   + concatenation whenever either operand is a string (bounded by
 *     T39_FE_STRING_CAP - 1 bytes). Numeric/bool operands are truncated toward
 *     zero to int32 and rendered like "%d" (matching 0x00439170/0x0043A780
 *     plus-handler formats "%s%d", "%d%s" and "%s/%d"); out-of-int32 values
 *     and over-cap results fail closed. Compound += follows the same rule.
 *   == != < > <= >=. Boolean values coerce to numeric 1/0 everywhere.
 *     Mixed string/number == and != use the original decimal atoi/strtol-style
 *     integer value of the string versus the truncated numeric value.
 *     Mixed string/number ordering is rejected fail-closed because its
 *     original numeric-field behavior is not proven.
 *   && || ! (short-circuiting)
 *   parenthesized subexpressions
 * Pure built-in calls (all other calls are rejected fail-closed):
 *   Strstr(string, string)       1-based character index of first match, or 0
 *   Strlen(string)               byte length; missing is empty (0)
 *   Integer(expr)                truncate numeric/bool/missing to int32
 *   String(fmt[, arg1[, arg2]])  bounded "%[0][width]d", "%s" and "%%" formatter
 *   Count(variable-or-index)     array length via optional host array_count hook
 *   VariableValue($|#, name[, default])
 *                               dynamic scalar lookup via find_var; missing
 *                               variable yields default (or false when absent)
 *   ExistSave(expr)              read-only save-slot existence query via the
 *                               optional host exist_save hook; returns
 *                               numeric 1.0 (exists) or 0.0 (absent)
 * Impure native built-in calls (each evaluation invokes its host hook; results
 * are never cached; a NULL hook fails closed with T39_FE_ERR_UNSUPPORTED):
 *   Random(max)                  exact 0x0043A8B3..0x0043A94F semantics via
 *                               optional host random_max hook; max == 0.0
 *                               returns 0.0 without touching RNG state
 *   Time([expr])                 seconds since 1970 via optional time_now hook
 *                               (0x0043BEF6 handler); optional argument is
 *                               evaluated and discarded like the original
 *   PassageTime(var)             passage-time query via optional passage_time
 *                               hook (0x0043ACCE handler); argument must be a
 *                               plain variable reference, evaluated read-only
 *   ModuleFileName([expr])       module-file hook via optional module_file_name
 *                               (0x0043BAD3 handler); returns the hook value
 *                               (0.0 when no argument is supplied)
 * Read-only indexed paths such as #arr[0] or #arr[$i] are accepted only when
 * the optional host array_get hook is supplied. Indexed assignment lvalues
 * such as #arr[$i] = expr are accepted only when array_set is supplied; the
 * complete target path and rhs value are planned read-only before one commit.
 * Index expressions must evaluate to finite integral numbers.
 *
 * Missing-value semantics (verified from startup_lifted.c 0x00439170 /
 * 0x00438820): an absent scalar or array record is an empty record whose
 * numeric value is 0.0, string value is empty and truth value is false. The
 * evaluator represents that as T39_FE_MISSING and applies it per context:
 * numeric/comparison with number -> 0.0, string operations -> "", logical ->
 * false. Reads never create guest records. Missing read-modify-write targets
 * remain fail-closed without writes.
 * Both '$' and '#' variable sigils are accepted, as are bare identifiers,
 * including multi-byte identifier bytes whose trail byte is below 0x81.
 * Quoted strings preserve literal '$', '#', '@' bytes; backslash, quote,
 * newline, CR and tab escapes are decoded as before. Member access, unknown
 * function calls and all other syntax are rejected fail-closed.
 *
 * Host callback contract:
 * - Read callbacks (find_var/read_bool/cache_get) MUST NOT mutate script state.
 * - find_var returns T39_FE_LOOKUP_FOUND and fills *out when found,
 *   T39_FE_LOOKUP_MISSING when the read-only lookup proves the record absent,
 *   or T39_FE_LOOKUP_ERROR on any host/memory error. Reads must never create
 *   variables.
 * - read_bool returns 1 and stores 0/1 in *out_truth; a host may treat a
 *   missing variable as false. Returning 0 is a hard host error.
 * - set_num/set_str/copy_var return nonzero on success. If one fails the
 *   evaluator reports T39_FE_ERR_WRITE; the host must not partially mutate on
 *   a failed callback.
 * - Boolean literals/results stored through set_num use 1.0 (true) or 0.0
 *   (false). String assignments use set_str with an explicit byte length.
 * - cache_get returns 1 on a host-cache hit, 0 otherwise. cache_put is an
 *   optional notification after a fresh find_var resolution.
 * - exist_save is optional and MUST be a pure read-only existence probe for
 *   the original engine save slot path. It returns 1 and stores 0 or 1 in
 *   *out_exists; returning 0 or storing any other value is a hard host error.
 *   The evaluator requires a finite integral numeric slot in
 *   [0, INT32_MAX] and reports T39_FE_ERR_UNSUPPORTED when the hook is NULL.
 */

enum {
    T39_FE_NAME_CAP = 96,
    T39_FE_STRING_CAP = 1024,
    T39_FE_INPUT_CAP = 2048,
    T39_FE_NODE_CAP = 128,
    T39_FE_DEPTH_CAP = 24,
    T39_FE_CACHE_CAP = 8,
    T39_FE_CALLEE_CAP = 32,
    T39_FE_CALL_MISS_SLOTS = 8
};

typedef enum T39FeType {
    T39_FE_NULL = 0,
    T39_FE_NUMBER = 1,
    T39_FE_BOOL = 2,
    T39_FE_STRING = 3,
    T39_FE_MISSING = 4
} T39FeType;

typedef enum T39FeLookupStatus {
    T39_FE_LOOKUP_ERROR = -1,
    T39_FE_LOOKUP_MISSING = 0,
    T39_FE_LOOKUP_FOUND = 1
} T39FeLookupStatus;

typedef struct T39FeValue {
    T39FeType type;
    int boolean;
    double number;
    size_t str_len;
    char string[T39_FE_STRING_CAP];
} T39FeValue;

typedef enum T39FeStatus {
    T39_FE_OK = 0,
    T39_FE_ERR_ARGUMENT,
    T39_FE_ERR_SYNTAX,
    T39_FE_ERR_UNSUPPORTED,
    T39_FE_ERR_FUNCTION_CALL,
    T39_FE_ERR_LIMIT,
    T39_FE_ERR_TYPE,
    T39_FE_ERR_VALUE,
    T39_FE_ERR_HOST,
    T39_FE_ERR_WRITE
} T39FeStatus;

typedef struct T39FeHost {
    void *ctx;

    /* Required when the statement reads a value variable. */
    int (*find_var)(void *ctx, const char *name, T39FeValue *out);

    /* Required when the statement commits the matching write kind. */
    int (*set_num)(void *ctx, const char *name, double value);
    int (*set_str)(void *ctx, const char *name, const char *value, size_t len);
    int (*copy_var)(void *ctx, const char *dst, const char *src);

    /* Used for boolean contexts including logical ops and '!'. */
    int (*read_bool)(void *ctx, const char *name, int *out_truth);

    /* Optional bounded lookup-cache hooks. */
    int (*cache_get)(void *ctx, const char *name, T39FeValue *out);
    void (*cache_put)(void *ctx, const char *name, const T39FeValue *value);

    /*
     * Optional read-only array hooks used by Count() and indexed paths.
     * path is a canonical variable path such as "#CgCategory" or
     * "#Cg[0][2]" (base sigil/name followed by decimal non-negative indices).
     * Both callbacks MUST be pure: no script-state mutation.
     * array_count returns 1 and stores the element count in *out_len;
     * array_get returns T39_FE_LOOKUP_FOUND and fills *out with a scalar
     * value, T39_FE_LOOKUP_MISSING when no record exists, or
     * T39_FE_LOOKUP_ERROR on any host/memory error. A proven type-0 zeroed
     * record is reported as MISSING. Reads must never create records. When
     * either read hook is NULL the related expression fails closed without
     * invoking any other host callback.
     *
     * array_set is optional and is invoked at most once, only after the full
     * plan succeeds. path uses the same canonical bracket form as array_get;
     * value is NUMBER or STRING (never BOOL/MISSING). The host must preserve
     * the exact #name/<idx>/... record layout and fail without partial state
     * mutation on any error.
     */
    int (*array_count)(void *ctx, const char *path, uint32_t *out_len);
    int (*array_get)(void *ctx, const char *path, T39FeValue *out);
    int (*array_set)(void *ctx, const char *path, const T39FeValue *value);

    /*
     * Optional read-only save-existence hook for ExistSave(slot).
     * slot is a validated non-negative 32-bit integer. The callback MUST NOT
     * create, modify, delete or otherwise mutate saves or script state.
     * Returns 1 on a successful query and stores 0/1 in *out_exists;
     * returning 0 is a hard host error. When NULL ExistSave fails closed.
     */
    int (*exist_save)(void *ctx, int32_t slot, int *out_exists);

    /*
     * Optional impure built-in hooks. They are invoked on every evaluation of
     * the corresponding call and their results are never cached.
     * - time_now returns 1 and stores the current original 0x0043BEF6 value
     *   (signed seconds since 1970 as double) in *out_seconds; 0 is a hard
     *   host error.
     * - random_max returns 1 and stores the exact original Random(max) double
     *   result in *out_value for a finite non-zero max; 0 is a hard host error.
     *   The evaluator never invokes this hook for max == 0.0, matching the
     *   original early return that leaves the CRT RNG state untouched.
     * - passage_time receives the plain variable name (including sigil) whose
     *   read-only evaluation produced the discarded argument value; returns 1
     *   and stores the original 0x0043ACCE double result in *out_value.
     * - module_file_name receives the evaluated optional argument (0.0 when
     *   none) and returns 1 with the double result in *out_value.
     * Returning 0 is a hard host error (T39_FE_ERR_HOST). Non-finite returned
     * values are rejected as T39_FE_ERR_VALUE.
     */
    int (*time_now)(void *ctx, double *out_seconds);
    int (*random_max)(void *ctx, double max, double *out_value);
    int (*passage_time)(void *ctx, const char *name, double *out_value);
    int (*module_file_name)(void *ctx, double arg, double *out_value);

    /*
     * Per-call local cache capacity. 0 selects T39_FE_CACHE_CAP; values above
     * T39_FE_CACHE_CAP are clamped. Host hooks, when supplied, are used in
     * addition to this bounded local cache.
     */
    uint32_t cache_limit;
} T39FeHost;

typedef struct T39FeResult {
    T39FeStatus status;
    size_t error_pos;
    T39FeValue value;
    uint32_t nodes;
    uint32_t cache_hits;
    uint32_t cache_misses;
    uint32_t find_var_calls;
    uint32_t read_bool_calls;
    uint32_t cache_get_calls;
    uint32_t cache_put_calls;
    uint32_t write_calls;
    /*
     * For T39_FE_ERR_FUNCTION_CALL: bounded ASCII-only callee identifier
     * (non-identifier bytes become '_'; never contains raw script text).
     * Empty for all other statuses.
     */
    char call_name[T39_FE_CALLEE_CAP];
} T39FeResult;

typedef struct T39FeCallMissEntry {
    char name[T39_FE_CALLEE_CAP];
    uint32_t count;
} T39FeCallMissEntry;

typedef struct T39FeCallMissCounter {
    T39FeCallMissEntry entries[T39_FE_CALL_MISS_SLOTS];
    uint32_t function_misses;
    uint32_t overflow;
} T39FeCallMissCounter;

void t39_fe_value_init(T39FeValue *value);
void t39_fe_value_number(T39FeValue *value, double number);
void t39_fe_value_bool(T39FeValue *value, int boolean);
int t39_fe_value_string(T39FeValue *value, const char *text, size_t len);

/*
 * Truthiness: bool -> itself; number -> nonzero; string -> false for empty,
 * "0", "false" and "FALSE", true otherwise (matching the guest helper).
 */
int t39_fe_value_truthy(const T39FeValue *value);

/*
 * Dry-run validation: parses and evaluates read-only, verifies types, numeric
 * edge cases, limits and callback availability, but NEVER invokes a write
 * callback. Returns 1 on success, 0 on any error.
 */
int t39_fe_validate(const T39FeHost *host, const char *src, size_t len,
                    T39FeResult *out);

/*
 * Full evaluation: performs the same dry-run plan and then commits the single
 * pending write (if any). Returns 1 only when the whole statement succeeded;
 * on any unsupported/error case returns 0 with zero write callback calls.
 */
int t39_fe_eval(const T39FeHost *host, const char *src, size_t len,
                T39FeResult *out);

/* NUL-terminated convenience wrapper; src must not exceed T39_FE_INPUT_CAP. */
int t39_fe_eval_cstr(const T39FeHost *host, const char *src, T39FeResult *out);

const char *t39_fe_status_name(T39FeStatus status);

/* Record a bounded per-callee count for a T39_FE_ERR_FUNCTION_CALL result.
 * Other statuses are ignored; unnamed callees and slots beyond the fixed
 * table increment overflow. call_name is already sanitized ASCII. */
void t39_fe_call_miss_note(T39FeCallMissCounter *counter,
                           const T39FeResult *result);

#ifdef __cplusplus
}
#endif

#endif /* B04_T39_FAST_EVAL_H */
