#include "t39_fast_eval.h"

#include <float.h>
#include <math.h>
#include <string.h>

enum {
    FE_NODE_NUM = 1,
    FE_NODE_BOOL,
    FE_NODE_STRING,
    FE_NODE_VAR,
    FE_NODE_UNARY,
    FE_NODE_BINARY,
    FE_NODE_INDEX,
    FE_NODE_CALL
};

enum {
    FE_CALL_STRSTR = 1,
    FE_CALL_COUNT,
    FE_CALL_VARIABLE_VALUE,
    FE_CALL_EXIST_SAVE,
    FE_CALL_STRLEN,
    FE_CALL_INTEGER,
    FE_CALL_STRING,
    FE_CALL_RANDOM,
    FE_CALL_PASSAGE_TIME,
    FE_CALL_TIME,
    FE_CALL_MODULE_FILENAME
};

enum {
    FE_UNARY_NEG = 1,
    FE_UNARY_POS,
    FE_UNARY_NOT
};

enum {
    FE_BIN_ADD = 1,
    FE_BIN_SUB,
    FE_BIN_MUL,
    FE_BIN_DIV,
    FE_BIN_MOD,
    FE_BIN_EQ,
    FE_BIN_NE,
    FE_BIN_LT,
    FE_BIN_GT,
    FE_BIN_LE,
    FE_BIN_GE,
    FE_BIN_AND,
    FE_BIN_OR
};

typedef enum FeAction {
    FE_ACT_EXPR = 0,
    FE_ACT_SET,
    FE_ACT_ADD,
    FE_ACT_SUB,
    FE_ACT_MUL,
    FE_ACT_DIV,
    FE_ACT_PRE_INC,
    FE_ACT_PRE_DEC,
    FE_ACT_POST_INC,
    FE_ACT_POST_DEC
} FeAction;

typedef struct FeNode {
    uint8_t kind;
    uint8_t op;
    uint8_t argc;
    uint8_t reserved;
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t off;
    uint32_t len;
    double number;
} FeNode;

typedef struct FeParser {
    const char *src;
    size_t len;
    size_t pos;
    FeNode nodes[T39_FE_NODE_CAP];
    uint32_t node_count;
    uint32_t depth;
    T39FeStatus status;
    size_t error_pos;
    char call_name[T39_FE_CALLEE_CAP];
} FeParser;

typedef struct FeParsedStmt {
    FeAction action;
    uint32_t rhs;
    uint32_t target_off;
    uint32_t target_len;
    uint32_t target_node; /* UINT32_MAX for scalar target, else INDEX/VAR root */
} FeParsedStmt;

typedef struct FeCacheEntry {
    int used;
    int has_value;
    int has_missing;
    int has_bool;
    int bool_value;
    char name[T39_FE_NAME_CAP];
    T39FeValue value;
} FeCacheEntry;

typedef enum FePendingKind {
    FE_PENDING_NONE = 0,
    FE_PENDING_SET_NUM,
    FE_PENDING_SET_STR,
    FE_PENDING_COPY,
    FE_PENDING_ARRAY_SET
} FePendingKind;

enum { FE_PATH_CAP = 256 };

typedef struct FePending {
    FePendingKind kind;
    char target[T39_FE_NAME_CAP];
    char source[T39_FE_NAME_CAP];
    char path[FE_PATH_CAP];
    T39FeValue value;
} FePending;

typedef struct FeEval {
    const T39FeHost *host;
    const char *src;
    const FeNode *nodes;
    uint32_t node_count;
    FeCacheEntry cache[T39_FE_CACHE_CAP];
    uint32_t cache_count;
    uint32_t cache_limit;
    FePending pending;
    T39FeStatus status;
    size_t error_pos;
    uint32_t cache_hits;
    uint32_t cache_misses;
    uint32_t find_var_calls;
    uint32_t read_bool_calls;
    uint32_t cache_get_calls;
    uint32_t cache_put_calls;
    uint32_t write_calls;
} FeEval;

static int fe_finite(double value)
{
    return value == value && value <= DBL_MAX && value >= -DBL_MAX;
}

static void fe_copy_value(T39FeValue *dst, const T39FeValue *src)
{
    memcpy(dst, src, sizeof(*dst));
}

void t39_fe_value_init(T39FeValue *value)
{
    if (value == NULL)
        return;
    memset(value, 0, sizeof(*value));
    value->type = T39_FE_NULL;
}

void t39_fe_value_number(T39FeValue *value, double number)
{
    if (value == NULL)
        return;
    t39_fe_value_init(value);
    value->type = T39_FE_NUMBER;
    value->number = number;
}

void t39_fe_value_bool(T39FeValue *value, int boolean)
{
    if (value == NULL)
        return;
    t39_fe_value_init(value);
    value->type = T39_FE_BOOL;
    value->boolean = boolean != 0 ? 1 : 0;
}

static void fe_value_missing(T39FeValue *value)
{
    t39_fe_value_init(value);
    if (value != NULL)
        value->type = T39_FE_MISSING;
}

int t39_fe_value_string(T39FeValue *value, const char *text, size_t len)
{
    if (value == NULL || (text == NULL && len != 0u) ||
        len >= (size_t)T39_FE_STRING_CAP)
        return 0;
    t39_fe_value_init(value);
    value->type = T39_FE_STRING;
    value->str_len = len;
    if (len != 0u)
        memcpy(value->string, text, len);
    value->string[len] = '\0';
    return 1;
}

static int fe_bytes_equal_cstr(const char *bytes, size_t len, const char *text)
{
    size_t n = strlen(text);
    return len == n && (n == 0u || memcmp(bytes, text, n) == 0);
}

int t39_fe_value_truthy(const T39FeValue *value)
{
    if (value == NULL)
        return 0;
    switch (value->type) {
    case T39_FE_BOOL:
        return value->boolean != 0;
    case T39_FE_NUMBER:
        return fe_finite(value->number) && value->number != 0.0;
    case T39_FE_STRING:
        if (value->str_len == 0u)
            return 0;
        if (fe_bytes_equal_cstr(value->string, value->str_len, "0") ||
            fe_bytes_equal_cstr(value->string, value->str_len, "false") ||
            fe_bytes_equal_cstr(value->string, value->str_len, "FALSE"))
            return 0;
        return 1;
    case T39_FE_MISSING:
        return 0;
    default:
        return 0;
    }
}

void t39_fe_call_miss_note(T39FeCallMissCounter *counter,
                           const T39FeResult *result)
{
    const char *name;
    uint32_t i;
    if (counter == NULL || result == NULL ||
        result->status != T39_FE_ERR_FUNCTION_CALL)
        return;
    ++counter->function_misses;
    name = result->call_name;
    if (name[0] == '\0') {
        ++counter->overflow;
        return;
    }
    for (i = 0u; i < (uint32_t)T39_FE_CALL_MISS_SLOTS; ++i) {
        if (counter->entries[i].count != 0u &&
            strcmp(counter->entries[i].name, name) == 0) {
            ++counter->entries[i].count;
            return;
        }
    }
    for (i = 0u; i < (uint32_t)T39_FE_CALL_MISS_SLOTS; ++i) {
        if (counter->entries[i].count == 0u) {
            size_t j = 0u;
            while (j + 1u < sizeof(counter->entries[i].name) &&
                   name[j] != '\0') {
                counter->entries[i].name[j] = name[j];
                ++j;
            }
            counter->entries[i].name[j] = '\0';
            counter->entries[i].count = 1u;
            return;
        }
    }
    ++counter->overflow;
}

const char *t39_fe_status_name(T39FeStatus status)
{
    switch (status) {
    case T39_FE_OK: return "ok";
    case T39_FE_ERR_ARGUMENT: return "argument";
    case T39_FE_ERR_SYNTAX: return "syntax";
    case T39_FE_ERR_UNSUPPORTED: return "unsupported";
    case T39_FE_ERR_FUNCTION_CALL: return "function_call";
    case T39_FE_ERR_LIMIT: return "limit";
    case T39_FE_ERR_TYPE: return "type";
    case T39_FE_ERR_VALUE: return "value";
    case T39_FE_ERR_HOST: return "host";
    case T39_FE_ERR_WRITE: return "write";
    default: return "unknown";
    }
}

static void p_fail(FeParser *p, T39FeStatus status, size_t pos)
{
    if (p->status == T39_FE_OK) {
        p->status = status;
        p->error_pos = pos;
    }
}

static void p_skip_ws(FeParser *p)
{
    while (p->pos < p->len) {
        char c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            ++p->pos;
        else
            break;
    }
}

static int fe_is_digit(unsigned char c)
{
    return c >= (unsigned char)'0' && c <= (unsigned char)'9';
}

static int fe_is_alpha(unsigned char c)
{
    return (c >= (unsigned char)'A' && c <= (unsigned char)'Z') ||
           (c >= (unsigned char)'a' && c <= (unsigned char)'z');
}

static int fe_is_name_char(unsigned char c)
{
    return fe_is_alpha(c) || fe_is_digit(c) || c == (unsigned char)'_' ||
           c >= 0x80u;
}

static int fe_is_ident_start(unsigned char c)
{
    return fe_is_alpha(c) || c == (unsigned char)'_' || c >= 0x80u;
}

/*
 * Consume a name run. A lead byte >= 0x81 owns the following byte even when
 * that trail byte is ASCII punctuation or whitespace below 0x81 (CP932/GBK),
 * mirroring the scanner in 0x00472E50. Without this, localized variable names
 * whose CP932 trail byte is below 0x81 are cut in half and rejected.
 */
static size_t fe_scan_name_run(const char *src, size_t len, size_t i)
{
    while (i < len) {
        unsigned char c = (unsigned char)src[i];
        if (c >= 0x81u) {
            i += 1u;
            if (i < len)
                i += 1u;
            continue;
        }
        if (!fe_is_name_char(c))
            break;
        ++i;
    }
    return i;
}

static int fe_name_is_bool(const char *src, size_t off, size_t len)
{
    return (len == 4u && memcmp(src + off, "true", 4u) == 0) ||
           (len == 5u && memcmp(src + off, "false", 5u) == 0);
}

static int fe_name_is_reserved(const char *src, size_t off, size_t len)
{
    static const char *const words[] = {
        "if", "else", "while", "for", "return", "function",
        "chapter", "scene", "loop", "break", "continue", "switch",
        "case", "default", "goto"
    };
    size_t i;
    if (len == 0u || src[off] == '$' || src[off] == '#')
        return 0;
    for (i = 0u; i < sizeof(words) / sizeof(words[0]); ++i) {
        size_t n = strlen(words[i]);
        if (len == n && memcmp(src + off, words[i], n) == 0)
            return 1;
    }
    return 0;
}

/*
 * Scan a variable token. Returns 1 on a token, 0 when no token starts here,
 * -1 for a malformed sigil token. The name includes its '$'/'#' sigil.
 */
static int fe_scan_var(const char *src, size_t len, size_t pos,
                       size_t *out_len, size_t *out_end)
{
    unsigned char c;
    size_t i = pos;
    size_t start_name;

    if (pos >= len)
        return 0;
    c = (unsigned char)src[pos];
    if (c == (unsigned char)'$' || c == (unsigned char)'#') {
        ++i;
        start_name = i;
        i = fe_scan_name_run(src, len, i);
        if (i == start_name)
            return -1;
    } else if (fe_is_ident_start(c)) {
        i = fe_scan_name_run(src, len, i);
    } else {
        return 0;
    }
    *out_len = i - pos;
    *out_end = i;
    return 1;
}

static uint32_t p_make_node(FeParser *p, uint8_t kind, size_t pos)
{
    uint32_t index;
    if (p->node_count >= (uint32_t)T39_FE_NODE_CAP) {
        p_fail(p, T39_FE_ERR_LIMIT, pos);
        return UINT32_MAX;
    }
    index = p->node_count++;
    memset(&p->nodes[index], 0, sizeof(p->nodes[index]));
    p->nodes[index].kind = kind;
    return index;
}

static uint32_t p_make_unary(FeParser *p, uint8_t op, uint32_t child,
                             size_t pos)
{
    uint32_t index = p_make_node(p, FE_NODE_UNARY, pos);
    if (index == UINT32_MAX)
        return index;
    p->nodes[index].op = op;
    p->nodes[index].a = child;
    return index;
}

static uint32_t p_make_binary(FeParser *p, uint8_t op, uint32_t left,
                              uint32_t right, size_t pos)
{
    uint32_t index = p_make_node(p, FE_NODE_BINARY, pos);
    if (index == UINT32_MAX)
        return index;
    p->nodes[index].op = op;
    p->nodes[index].a = left;
    p->nodes[index].b = right;
    return index;
}

static uint32_t p_parse_or(FeParser *p);

static uint32_t p_parse_number(FeParser *p)
{
    size_t start = p->pos;
    size_t i = start;
    double value = 0.0;
    double scale = 0.1;
    int exponent = 0;
    int exp_negative = 0;
    uint32_t index;

    while (i < p->len && fe_is_digit((unsigned char)p->src[i])) {
        value = value * 10.0 + (double)(p->src[i] - '0');
        if (!fe_finite(value)) {
            p_fail(p, T39_FE_ERR_VALUE, start);
            return UINT32_MAX;
        }
        ++i;
    }
    if (i < p->len && p->src[i] == '.') {
        ++i;
        if (i >= p->len || !fe_is_digit((unsigned char)p->src[i])) {
            p_fail(p, T39_FE_ERR_SYNTAX, i);
            return UINT32_MAX;
        }
        while (i < p->len && fe_is_digit((unsigned char)p->src[i])) {
            value += (double)(p->src[i] - '0') * scale;
            scale *= 0.1;
            ++i;
        }
        if (!fe_finite(value)) {
            p_fail(p, T39_FE_ERR_VALUE, start);
            return UINT32_MAX;
        }
    }
    if (i < p->len && (p->src[i] == 'e' || p->src[i] == 'E')) {
        ++i;
        if (i < p->len && (p->src[i] == '+' || p->src[i] == '-')) {
            exp_negative = p->src[i] == '-';
            ++i;
        }
        if (i >= p->len || !fe_is_digit((unsigned char)p->src[i])) {
            p_fail(p, T39_FE_ERR_SYNTAX, i);
            return UINT32_MAX;
        }
        while (i < p->len && fe_is_digit((unsigned char)p->src[i])) {
            if (exponent < 1000)
                exponent = exponent * 10 + (int)(p->src[i] - '0');
            ++i;
        }
    }
    if (i < p->len &&
        (fe_is_name_char((unsigned char)p->src[i]) || p->src[i] == '.')) {
        p_fail(p, T39_FE_ERR_SYNTAX, i);
        return UINT32_MAX;
    }
    if (exponent > 308 && value != 0.0) {
        p_fail(p, T39_FE_ERR_VALUE, start);
        return UINT32_MAX;
    }
    if (exponent <= 308) {
        int e;
        for (e = 0; e < exponent; ++e) {
            if (exp_negative)
                value /= 10.0;
            else
                value *= 10.0;
            if (!exp_negative && !fe_finite(value)) {
                p_fail(p, T39_FE_ERR_VALUE, start);
                return UINT32_MAX;
            }
        }
    }
    if (!fe_finite(value)) {
        p_fail(p, T39_FE_ERR_VALUE, start);
        return UINT32_MAX;
    }
    p->pos = i;
    index = p_make_node(p, FE_NODE_NUM, start);
    if (index == UINT32_MAX)
        return index;
    p->nodes[index].number = value;
    return index;
}

static uint32_t p_parse_string(FeParser *p)
{
    size_t start = p->pos;
    size_t raw_start;
    size_t raw_len;
    size_t decoded_len = 0u;
    uint32_t index;

    ++p->pos; /* opening quote */
    raw_start = p->pos;
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos];
        if (c == (unsigned char)'"') {
            raw_len = p->pos - raw_start;
            ++p->pos;
            index = p_make_node(p, FE_NODE_STRING, start);
            if (index == UINT32_MAX)
                return index;
            p->nodes[index].off = (uint32_t)raw_start;
            p->nodes[index].len = (uint32_t)raw_len;
            p->nodes[index].a = (uint32_t)decoded_len;
            return index;
        }
        if (c == (unsigned char)'\\') {
            unsigned char e;
            size_t esc_pos = p->pos;
            ++p->pos;
            if (p->pos >= p->len) {
                p_fail(p, T39_FE_ERR_SYNTAX, esc_pos);
                return UINT32_MAX;
            }
            e = (unsigned char)p->src[p->pos];
            if (e != (unsigned char)'\\' && e != (unsigned char)'"' &&
                e != (unsigned char)'n' && e != (unsigned char)'r' &&
                e != (unsigned char)'t') {
                p_fail(p, T39_FE_ERR_UNSUPPORTED, esc_pos);
                return UINT32_MAX;
            }
            ++p->pos;
        } else {
            if (c == (unsigned char)'\n' || c == (unsigned char)'\r') {
                p_fail(p, T39_FE_ERR_SYNTAX, p->pos);
                return UINT32_MAX;
            }
            if (c < 0x20u) {
                p_fail(p, T39_FE_ERR_UNSUPPORTED, p->pos);
                return UINT32_MAX;
            }
            /* Quoted bytes are literal, including $ / # / @ (original
             * 0x0043A780 string branch copies bytes up to the closing quote). */
            ++p->pos;
        }
        ++decoded_len;
        if (decoded_len >= (size_t)T39_FE_STRING_CAP) {
            p_fail(p, T39_FE_ERR_VALUE, start);
            return UINT32_MAX;
        }
    }
    p_fail(p, T39_FE_ERR_SYNTAX, start);
    return UINT32_MAX;
}

static size_t p_skip_ws_at(const FeParser *p, size_t pos)
{
    while (pos < p->len) {
        char c = p->src[pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            ++pos;
        else
            break;
    }
    return pos;
}

static void p_set_call_name(FeParser *p, size_t start, size_t len)
{
    size_t i;
    if (start > p->len)
        return;
    if (len > p->len - start)
        len = p->len - start;
    for (i = 0u; i < len && i + 1u < (size_t)T39_FE_CALLEE_CAP; ++i) {
        unsigned char c = (unsigned char)p->src[start + i];
        if ((c >= (unsigned char)'A' && c <= (unsigned char)'Z') ||
            (c >= (unsigned char)'a' && c <= (unsigned char)'z') ||
            (c >= (unsigned char)'0' && c <= (unsigned char)'9') ||
            c == (unsigned char)'_')
            p->call_name[i] = (char)c;
        else
            p->call_name[i] = '_';
    }
    p->call_name[i] = '\0';
}

static uint32_t p_parse_call(FeParser *p, uint8_t builtin, size_t name_start,
                             size_t open_pos);

static uint32_t p_parse_primary(FeParser *p)
{
    size_t start;
    size_t name_len = 0u;
    size_t end = 0u;
    int vr;
    unsigned char c;
    uint32_t index;

    p_skip_ws(p);
    if (p->pos >= p->len) {
        p_fail(p, T39_FE_ERR_SYNTAX, p->pos);
        return UINT32_MAX;
    }
    start = p->pos;
    c = (unsigned char)p->src[p->pos];

    if (c == (unsigned char)'(') {
        uint32_t inner;
        ++p->pos;
        if (p->depth >= (uint32_t)T39_FE_DEPTH_CAP) {
            p_fail(p, T39_FE_ERR_LIMIT, start);
            return UINT32_MAX;
        }
        ++p->depth;
        inner = p_parse_or(p);
        --p->depth;
        if (inner == UINT32_MAX)
            return UINT32_MAX;
        p_skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != ')') {
            p_fail(p, T39_FE_ERR_SYNTAX, p->pos);
            return UINT32_MAX;
        }
        ++p->pos;
        return inner;
    }
    if (c == (unsigned char)'"')
        return p_parse_string(p);
    if (fe_is_digit(c))
        return p_parse_number(p);

    vr = fe_scan_var(p->src, p->len, p->pos, &name_len, &end);
    if (vr < 0) {
        p_fail(p, T39_FE_ERR_SYNTAX, start);
        return UINT32_MAX;
    }
    if (vr == 0) {
        p_fail(p, T39_FE_ERR_SYNTAX, start);
        return UINT32_MAX;
    }
    if (name_len >= (size_t)T39_FE_NAME_CAP) {
        p_fail(p, T39_FE_ERR_LIMIT, start);
        return UINT32_MAX;
    }
    if (fe_name_is_bool(p->src, start, name_len)) {
        p->pos = end;
        index = p_make_node(p, FE_NODE_BOOL, start);
        if (index == UINT32_MAX)
            return index;
        p->nodes[index].a = (p->src[start] == 't') ? 1u : 0u;
        return index;
    }
    if (fe_name_is_reserved(p->src, start, name_len)) {
        p_fail(p, T39_FE_ERR_UNSUPPORTED, start);
        return UINT32_MAX;
    }

    /* Whitelisted pure built-in calls; only the exact ASCII spelling with an
     * immediately following '(' is accepted. Everything else stays a
     * fail-closed function_call rejection. */
    if (end < p->len && p->src[end] == '(') {
        uint8_t builtin = 0u;
        if (name_len == 6u && memcmp(p->src + start, "Strstr", 6u) == 0)
            builtin = FE_CALL_STRSTR;
        else if (name_len == 5u && memcmp(p->src + start, "Count", 5u) == 0)
            builtin = FE_CALL_COUNT;
        else if (name_len == 13u &&
                 memcmp(p->src + start, "VariableValue", 13u) == 0)
            builtin = FE_CALL_VARIABLE_VALUE;
        else if (name_len == 9u &&
                 memcmp(p->src + start, "ExistSave", 9u) == 0)
            builtin = FE_CALL_EXIST_SAVE;
        else if (name_len == 6u &&
                 memcmp(p->src + start, "Strlen", 6u) == 0)
            builtin = FE_CALL_STRLEN;
        else if (name_len == 7u &&
                 memcmp(p->src + start, "Integer", 7u) == 0)
            builtin = FE_CALL_INTEGER;
        else if (name_len == 6u &&
                 memcmp(p->src + start, "String", 6u) == 0)
            builtin = FE_CALL_STRING;
        else if (name_len == 6u &&
                 memcmp(p->src + start, "Random", 6u) == 0)
            builtin = FE_CALL_RANDOM;
        else if (name_len == 11u &&
                 memcmp(p->src + start, "PassageTime", 11u) == 0)
            builtin = FE_CALL_PASSAGE_TIME;
        else if (name_len == 4u &&
                 memcmp(p->src + start, "Time", 4u) == 0)
            builtin = FE_CALL_TIME;
        else if (name_len == 14u &&
                 memcmp(p->src + start, "ModuleFileName", 14u) == 0)
            builtin = FE_CALL_MODULE_FILENAME;
        if (builtin != 0u)
            return p_parse_call(p, builtin, start, end);
    }

    {
        size_t q = p_skip_ws_at(p, end);
        if (q < p->len && !(q == end && p->src[q] == '[')) {
            if (p->src[q] == '(' || p->src[q] == '[' || p->src[q] == '.') {
                if (p->src[q] == '(' && p->status == T39_FE_OK)
                    p_set_call_name(p, start, name_len);
                p_fail(p,
                       p->src[q] == '(' ? T39_FE_ERR_FUNCTION_CALL
                                        : T39_FE_ERR_UNSUPPORTED,
                       q);
                return UINT32_MAX;
            }
        }
    }
    p->pos = end;
    index = p_make_node(p, FE_NODE_VAR, start);
    if (index == UINT32_MAX)
        return index;
    p->nodes[index].off = (uint32_t)start;
    p->nodes[index].len = (uint32_t)name_len;
    /* Read-only indexed path: #arr[expr]... (no whitespace before '['). */
    while (p->pos < p->len && p->src[p->pos] == '[') {
        uint32_t idx_expr;
        uint32_t idx_node;
        size_t bracket = p->pos;
        ++p->pos;
        if (p->depth >= (uint32_t)T39_FE_DEPTH_CAP) {
            p_fail(p, T39_FE_ERR_LIMIT, bracket);
            return UINT32_MAX;
        }
        ++p->depth;
        idx_expr = p_parse_or(p);
        --p->depth;
        if (idx_expr == UINT32_MAX)
            return UINT32_MAX;
        p_skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != ']') {
            p_fail(p, T39_FE_ERR_SYNTAX, p->pos);
            return UINT32_MAX;
        }
        ++p->pos;
        idx_node = p_make_node(p, FE_NODE_INDEX, bracket);
        if (idx_node == UINT32_MAX)
            return UINT32_MAX;
        p->nodes[idx_node].a = index;
        p->nodes[idx_node].b = idx_expr;
        index = idx_node;
    }
    return index;
}

static uint32_t p_parse_call(FeParser *p, uint8_t builtin, size_t name_start,
                             size_t open_pos)
{
    uint32_t args[3];
    uint32_t arg_count = 0u;
    uint32_t min_args;
    uint32_t max_args;
    uint32_t call;

    if (builtin == FE_CALL_STRSTR) {
        min_args = 2u; max_args = 2u;
    } else if (builtin == FE_CALL_COUNT || builtin == FE_CALL_EXIST_SAVE ||
               builtin == FE_CALL_STRLEN || builtin == FE_CALL_INTEGER ||
               builtin == FE_CALL_RANDOM) {
        min_args = 1u; max_args = 1u;
    } else if (builtin == FE_CALL_PASSAGE_TIME) {
        min_args = 1u; max_args = 1u;
    } else if (builtin == FE_CALL_TIME ||
               builtin == FE_CALL_MODULE_FILENAME) {
        min_args = 0u; max_args = 1u;
    } else if (builtin == FE_CALL_STRING) {
        min_args = 1u; max_args = 3u;
    } else {
        min_args = 2u; max_args = 3u;
    }
    if (p->depth >= (uint32_t)T39_FE_DEPTH_CAP) {
        p_fail(p, T39_FE_ERR_LIMIT, open_pos);
        return UINT32_MAX;
    }
    p->pos = open_pos + 1u;
    ++p->depth;
    p_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == ')') {
        ++p->pos;
        --p->depth;
        if (min_args == 0u) {
            call = p_make_node(p, FE_NODE_CALL, name_start);
            if (call == UINT32_MAX)
                return UINT32_MAX;
            p->nodes[call].op = builtin;
            p->nodes[call].argc = 0u;
            p->nodes[call].a = UINT32_MAX;
            p->nodes[call].b = UINT32_MAX;
            p->nodes[call].c = UINT32_MAX;
            return call;
        }
        p_fail(p, T39_FE_ERR_SYNTAX, open_pos);
        return UINT32_MAX;
    }
    for (;;) {
        uint32_t arg;
        p_skip_ws(p);
        if (p->pos >= p->len) {
            --p->depth;
            p_fail(p, T39_FE_ERR_SYNTAX, p->pos);
            return UINT32_MAX;
        }
        /* VariableValue's first argument is the literal sigil '#' or '$'. */
        if (builtin == FE_CALL_VARIABLE_VALUE && arg_count == 0u &&
            (p->src[p->pos] == '#' || p->src[p->pos] == '$')) {
            size_t sigil = p->pos;
            size_t q = p_skip_ws_at(p, sigil + 1u);
            if (q >= p->len || p->src[q] == ',' || p->src[q] == ')') {
                arg = p_make_node(p, FE_NODE_STRING, sigil);
                if (arg == UINT32_MAX) {
                    --p->depth;
                    return UINT32_MAX;
                }
                p->nodes[arg].off = (uint32_t)sigil;
                p->nodes[arg].len = 1u;
                p->nodes[arg].a = 1u;
                p->pos = sigil + 1u;
            } else {
                arg = p_parse_or(p);
            }
        } else {
            arg = p_parse_or(p);
        }
        if (arg == UINT32_MAX) {
            --p->depth;
            return UINT32_MAX;
        }
        if (arg_count >= 3u) {
            --p->depth;
            p_fail(p, T39_FE_ERR_LIMIT, p->pos);
            return UINT32_MAX;
        }
        args[arg_count++] = arg;
        p_skip_ws(p);
        if (p->pos < p->len && p->src[p->pos] == ',') {
            ++p->pos;
            continue;
        }
        break;
    }
    --p->depth;
    if (p->pos >= p->len || p->src[p->pos] != ')') {
        p_fail(p, T39_FE_ERR_SYNTAX, p->pos);
        return UINT32_MAX;
    }
    ++p->pos;
    if (arg_count < min_args || arg_count > max_args) {
        p_fail(p, T39_FE_ERR_SYNTAX, name_start);
        return UINT32_MAX;
    }
    call = p_make_node(p, FE_NODE_CALL, name_start);
    if (call == UINT32_MAX)
        return UINT32_MAX;
    p->nodes[call].op = builtin;
    p->nodes[call].argc = (uint8_t)arg_count;
    p->nodes[call].a = args[0];
    p->nodes[call].b = arg_count >= 2u ? args[1] : UINT32_MAX;
    p->nodes[call].c = arg_count >= 3u ? args[2] : UINT32_MAX;
    return call;
}

static uint32_t p_parse_unary(FeParser *p)
{
    size_t start;
    unsigned char c;
    uint8_t op;
    uint32_t child;
    uint32_t index;

    p_skip_ws(p);
    if (p->pos >= p->len) {
        p_fail(p, T39_FE_ERR_SYNTAX, p->pos);
        return UINT32_MAX;
    }
    start = p->pos;
    c = (unsigned char)p->src[p->pos];
    if (p->pos + 1u < p->len &&
        ((c == (unsigned char)'+' && p->src[p->pos + 1u] == '+') ||
         (c == (unsigned char)'-' && p->src[p->pos + 1u] == '-'))) {
        p_fail(p, T39_FE_ERR_UNSUPPORTED, start);
        return UINT32_MAX;
    }
    if (c != (unsigned char)'!' && c != (unsigned char)'-' &&
        c != (unsigned char)'+')
        return p_parse_primary(p);

    op = (c == (unsigned char)'!') ? FE_UNARY_NOT
         : (c == (unsigned char)'-') ? FE_UNARY_NEG : FE_UNARY_POS;
    ++p->pos;
    if (p->depth >= (uint32_t)T39_FE_DEPTH_CAP) {
        p_fail(p, T39_FE_ERR_LIMIT, start);
        return UINT32_MAX;
    }
    ++p->depth;
    child = p_parse_unary(p);
    --p->depth;
    if (child == UINT32_MAX)
        return UINT32_MAX;
    index = p_make_unary(p, op, child, start);
    return index;
}

static uint32_t p_parse_mul(FeParser *p)
{
    uint32_t left = p_parse_unary(p);
    if (left == UINT32_MAX)
        return UINT32_MAX;
    for (;;) {
        size_t op_pos;
        unsigned char c;
        uint8_t op;
        uint32_t right;
        uint32_t node;

        p_skip_ws(p);
        if (p->pos >= p->len)
            break;
        op_pos = p->pos;
        c = (unsigned char)p->src[p->pos];
        if (c != (unsigned char)'*' && c != (unsigned char)'/' &&
            c != (unsigned char)'%')
            break;
        if (p->pos + 1u < p->len && p->src[p->pos + 1u] == '=') {
            p_fail(p, T39_FE_ERR_UNSUPPORTED, op_pos);
            return UINT32_MAX;
        }
        op = (c == (unsigned char)'*') ? FE_BIN_MUL
             : (c == (unsigned char)'/') ? FE_BIN_DIV : FE_BIN_MOD;
        ++p->pos;
        right = p_parse_unary(p);
        if (right == UINT32_MAX)
            return UINT32_MAX;
        node = p_make_binary(p, op, left, right, op_pos);
        if (node == UINT32_MAX)
            return UINT32_MAX;
        left = node;
    }
    return left;
}

static uint32_t p_parse_add(FeParser *p)
{
    uint32_t left = p_parse_mul(p);
    if (left == UINT32_MAX)
        return UINT32_MAX;
    for (;;) {
        size_t op_pos;
        unsigned char c;
        unsigned char next;
        uint8_t op;
        uint32_t right;
        uint32_t node;

        p_skip_ws(p);
        if (p->pos >= p->len)
            break;
        op_pos = p->pos;
        c = (unsigned char)p->src[p->pos];
        if (c != (unsigned char)'+' && c != (unsigned char)'-')
            break;
        next = (unsigned char)(p->pos + 1u < p->len ? p->src[p->pos + 1u] : 0);
        if (next == c || next == (unsigned char)'=') {
            p_fail(p, T39_FE_ERR_UNSUPPORTED, op_pos);
            return UINT32_MAX;
        }
        op = (c == (unsigned char)'+') ? FE_BIN_ADD : FE_BIN_SUB;
        ++p->pos;
        right = p_parse_mul(p);
        if (right == UINT32_MAX)
            return UINT32_MAX;
        node = p_make_binary(p, op, left, right, op_pos);
        if (node == UINT32_MAX)
            return UINT32_MAX;
        left = node;
    }
    return left;
}

static uint32_t p_parse_rel(FeParser *p)
{
    uint32_t left = p_parse_add(p);
    if (left == UINT32_MAX)
        return UINT32_MAX;
    for (;;) {
        size_t op_pos;
        unsigned char c;
        uint8_t op;
        uint32_t right;
        uint32_t node;

        p_skip_ws(p);
        if (p->pos >= p->len)
            break;
        op_pos = p->pos;
        c = (unsigned char)p->src[p->pos];
        if (c != (unsigned char)'<' && c != (unsigned char)'>')
            break;
        if (p->pos + 1u < p->len && p->src[p->pos + 1u] == '=') {
            op = (c == (unsigned char)'<') ? FE_BIN_LE : FE_BIN_GE;
            p->pos += 2u;
        } else {
            op = (c == (unsigned char)'<') ? FE_BIN_LT : FE_BIN_GT;
            ++p->pos;
        }
        right = p_parse_add(p);
        if (right == UINT32_MAX)
            return UINT32_MAX;
        node = p_make_binary(p, op, left, right, op_pos);
        if (node == UINT32_MAX)
            return UINT32_MAX;
        left = node;
    }
    return left;
}

static uint32_t p_parse_eq(FeParser *p)
{
    uint32_t left = p_parse_rel(p);
    if (left == UINT32_MAX)
        return UINT32_MAX;
    for (;;) {
        size_t op_pos;
        unsigned char c;
        uint8_t op;
        uint32_t right;
        uint32_t node;

        p_skip_ws(p);
        if (p->pos >= p->len)
            break;
        op_pos = p->pos;
        c = (unsigned char)p->src[p->pos];
        if (c != (unsigned char)'=' && c != (unsigned char)'!')
            break;
        if (p->pos + 1u >= p->len || p->src[p->pos + 1u] != '=')
            break;
        op = (c == (unsigned char)'=') ? FE_BIN_EQ : FE_BIN_NE;
        p->pos += 2u;
        right = p_parse_rel(p);
        if (right == UINT32_MAX)
            return UINT32_MAX;
        node = p_make_binary(p, op, left, right, op_pos);
        if (node == UINT32_MAX)
            return UINT32_MAX;
        left = node;
    }
    return left;
}

static uint32_t p_parse_and(FeParser *p)
{
    uint32_t left = p_parse_eq(p);
    if (left == UINT32_MAX)
        return UINT32_MAX;
    for (;;) {
        size_t op_pos;
        uint32_t right;
        uint32_t node;

        p_skip_ws(p);
        if (p->pos >= p->len)
            break;
        if (p->src[p->pos] == '&') {
            if (p->pos + 1u >= p->len || p->src[p->pos + 1u] != '&') {
                p_fail(p, T39_FE_ERR_UNSUPPORTED, p->pos);
                return UINT32_MAX;
            }
            op_pos = p->pos;
            p->pos += 2u;
        } else {
            break;
        }
        right = p_parse_eq(p);
        if (right == UINT32_MAX)
            return UINT32_MAX;
        node = p_make_binary(p, FE_BIN_AND, left, right, op_pos);
        if (node == UINT32_MAX)
            return UINT32_MAX;
        left = node;
    }
    return left;
}

static uint32_t p_parse_or(FeParser *p)
{
    uint32_t left = p_parse_and(p);
    if (left == UINT32_MAX)
        return UINT32_MAX;
    for (;;) {
        size_t op_pos;
        uint32_t right;
        uint32_t node;

        p_skip_ws(p);
        if (p->pos >= p->len)
            break;
        if (p->src[p->pos] == '|') {
            if (p->pos + 1u >= p->len || p->src[p->pos + 1u] != '|') {
                p_fail(p, T39_FE_ERR_UNSUPPORTED, p->pos);
                return UINT32_MAX;
            }
            op_pos = p->pos;
            p->pos += 2u;
        } else {
            break;
        }
        right = p_parse_and(p);
        if (right == UINT32_MAX)
            return UINT32_MAX;
        node = p_make_binary(p, FE_BIN_OR, left, right, op_pos);
        if (node == UINT32_MAX)
            return UINT32_MAX;
        left = node;
    }
    return left;
}

static int p_finish_statement(FeParser *p)
{
    p_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == ';') {
        ++p->pos;
        p_skip_ws(p);
    }
    if (p->pos != p->len) {
        p_fail(p, T39_FE_ERR_SYNTAX, p->pos);
        return 0;
    }
    return 1;
}

static int p_try_lvalue(FeParser *p, FeParsedStmt *st)
{
    size_t start = p->pos;
    size_t name_len = 0u;
    size_t end = 0u;
    int vr = fe_scan_var(p->src, p->len, p->pos, &name_len, &end);

    if (vr != 1 || name_len >= (size_t)T39_FE_NAME_CAP ||
        fe_name_is_bool(p->src, p->pos, name_len) ||
        fe_name_is_reserved(p->src, p->pos, name_len))
        return 0;
    st->target_off = (uint32_t)start;
    st->target_len = (uint32_t)name_len;
    st->target_node = UINT32_MAX;
    p->pos = end;
    if (p->pos < p->len && p->src[p->pos] == '[') {
        uint32_t node = p_make_node(p, FE_NODE_VAR, start);
        if (node == UINT32_MAX)
            return -1;
        p->nodes[node].off = (uint32_t)start;
        p->nodes[node].len = (uint32_t)name_len;
        while (p->pos < p->len && p->src[p->pos] == '[') {
            size_t bracket = p->pos;
            uint32_t idx;
            uint32_t index_node;
            ++p->pos;
            if (p->depth >= (uint32_t)T39_FE_DEPTH_CAP) {
                p_fail(p, T39_FE_ERR_LIMIT, bracket);
                return -1;
            }
            ++p->depth;
            idx = p_parse_or(p);
            --p->depth;
            if (idx == UINT32_MAX)
                return -1;
            p_skip_ws(p);
            if (p->pos >= p->len || p->src[p->pos] != ']') {
                p_fail(p, T39_FE_ERR_SYNTAX, p->pos);
                return -1;
            }
            ++p->pos;
            index_node = p_make_node(p, FE_NODE_INDEX, bracket);
            if (index_node == UINT32_MAX)
                return -1;
            p->nodes[index_node].a = node;
            p->nodes[index_node].b = idx;
            node = index_node;
        }
        st->target_node = node;
    }
    return 1;
}

static int p_parse_statement(FeParser *p, FeParsedStmt *st)
{
    size_t start;
    size_t q;
    uint32_t node_count_before;
    int lv;

    memset(st, 0, sizeof(*st));
    st->rhs = UINT32_MAX;
    st->target_node = UINT32_MAX;
    p_skip_ws(p);
    if (p->pos >= p->len) {
        p_fail(p, T39_FE_ERR_ARGUMENT, p->pos);
        return 0;
    }
    start = p->pos;
    node_count_before = p->node_count;

    /* Prefix ++/-- statement (scalar or indexed lvalue). */
    if (p->pos + 1u < p->len &&
        ((p->src[p->pos] == '+' && p->src[p->pos + 1u] == '+') ||
         (p->src[p->pos] == '-' && p->src[p->pos + 1u] == '-'))) {
        int is_inc = p->src[p->pos] == '+';
        p->pos += 2u;
        p_skip_ws(p);
        lv = p_try_lvalue(p, st);
        if (lv <= 0) {
            if (lv == 0)
                p_fail(p, T39_FE_ERR_UNSUPPORTED, p->pos);
            return 0;
        }
        q = p_skip_ws_at(p, p->pos);
        if (q < p->len && (p->src[q] == '(' || p->src[q] == '[' ||
                           p->src[q] == '.')) {
            p_fail(p, T39_FE_ERR_UNSUPPORTED, q);
            return 0;
        }
        p->pos = q;
        if (!p_finish_statement(p))
            return 0;
        st->action = is_inc ? FE_ACT_PRE_INC : FE_ACT_PRE_DEC;
        return 1;
    }

    lv = p_try_lvalue(p, st);
    if (lv < 0)
        return 0;
    if (lv > 0) {
        q = p_skip_ws_at(p, p->pos);
        if (q + 1u < p->len &&
            ((p->src[q] == '+' && p->src[q + 1u] == '+') ||
             (p->src[q] == '-' && p->src[q + 1u] == '-'))) {
            int is_inc = p->src[q] == '+';
            p->pos = q + 2u;
            if (!p_finish_statement(p))
                return 0;
            st->action = is_inc ? FE_ACT_POST_INC : FE_ACT_POST_DEC;
            return 1;
        }
        if (q < p->len) {
            int is_assign = 0;
            FeAction action = FE_ACT_SET;
            size_t op_len = 1u;

            if (p->src[q] == '=' &&
                !(q + 1u < p->len && p->src[q + 1u] == '=')) {
                is_assign = 1;
            } else if (q + 1u < p->len && p->src[q + 1u] == '=') {
                if (p->src[q] == '+') {
                    is_assign = 1;
                    action = FE_ACT_ADD;
                    op_len = 2u;
                } else if (p->src[q] == '-') {
                    is_assign = 1;
                    action = FE_ACT_SUB;
                    op_len = 2u;
                } else if (p->src[q] == '*') {
                    is_assign = 1;
                    action = FE_ACT_MUL;
                    op_len = 2u;
                } else if (p->src[q] == '/') {
                    is_assign = 1;
                    action = FE_ACT_DIV;
                    op_len = 2u;
                } else if (p->src[q] == '%') {
                    p_fail(p, T39_FE_ERR_UNSUPPORTED, q);
                    return 0;
                }
            }
            if (is_assign) {
                uint32_t rhs;
                p->pos = q + op_len;
                p_skip_ws(p);
                if (p->pos >= p->len || p->src[p->pos] == ';') {
                    p_fail(p, T39_FE_ERR_SYNTAX, p->pos);
                    return 0;
                }
                rhs = p_parse_or(p);
                if (rhs == UINT32_MAX)
                    return 0;
                if (!p_finish_statement(p))
                    return 0;
                st->action = action;
                st->rhs = rhs;
                return 1;
            }
        }
    }

    {
        uint32_t root;
        p->pos = start;
        p->node_count = node_count_before;
        st->target_off = 0u;
        st->target_len = 0u;
        st->target_node = UINT32_MAX;
        root = p_parse_or(p);
        if (root == UINT32_MAX)
            return 0;
        if (!p_finish_statement(p))
            return 0;
        st->action = FE_ACT_EXPR;
        st->rhs = root;
        return 1;
    }
}

static int fe_normalize_value(const T39FeValue *in, T39FeValue *out)
{
    if (in == NULL || out == NULL)
        return 0;
    t39_fe_value_init(out);
    switch (in->type) {
    case T39_FE_NUMBER:
        if (!fe_finite(in->number))
            return 0;
        out->type = T39_FE_NUMBER;
        out->number = in->number;
        return 1;
    case T39_FE_BOOL:
        out->type = T39_FE_BOOL;
        out->boolean = in->boolean != 0 ? 1 : 0;
        return 1;
    case T39_FE_STRING:
        if (in->str_len >= (size_t)T39_FE_STRING_CAP)
            return 0;
        out->type = T39_FE_STRING;
        out->str_len = in->str_len;
        if (in->str_len != 0u)
            memcpy(out->string, in->string, in->str_len);
        out->string[in->str_len] = '\0';
        return 1;
    default:
        return 0;
    }
}

static T39FeValue fe_as_number(const T39FeValue *value)
{
    T39FeValue out;
    if (value->type == T39_FE_MISSING) {
        t39_fe_value_number(&out, 0.0);
        return out;
    }
    if (value->type == T39_FE_BOOL) {
        t39_fe_value_number(&out, value->boolean != 0 ? 1.0 : 0.0);
        return out;
    }
    return *value;
}

static T39FeValue fe_as_string(const T39FeValue *value)
{
    T39FeValue out;
    if (value->type == T39_FE_MISSING) {
        (void)t39_fe_value_string(&out, "", 0u);
        return out;
    }
    return *value;
}

static int fe_trunc_i32(double value, int32_t *out)
{
    if (out == NULL || !fe_finite(value))
        return 0;
    if (value < -2147483648.0 || value > 2147483647.0)
        return 0;
    *out = (int32_t)value;
    return 1;
}

static size_t fe_int_text(int32_t value, char *out, size_t cap)
{
    char digits[16];
    size_t n = 0u, i;
    uint32_t u;
    if (out == NULL || cap == 0u)
        return 0u;
    if (value < 0) {
        int64_t wide = -(int64_t)value;
        u = (uint32_t)wide;
    } else {
        u = (uint32_t)value;
    }
    do {
        digits[n++] = (char)('0' + (u % 10u));
        u /= 10u;
    } while (u != 0u && n < sizeof(digits));
    if (n + (value < 0 ? 1u : 0u) >= cap)
        return 0u;
    i = 0u;
    if (value < 0)
        out[i++] = '-';
    while (n > 0u)
        out[i++] = digits[--n];
    out[i] = '\0';
    return i;
}

/* Decimal atoi/strtol-style conversion used by the original mixed
 * string/number equality footprint (0x0043A43D..0x0043A4FC). Leading ASCII
 * whitespace and an optional sign are skipped; conversion stops at the first
 * non-digit and yields zero when no digits are present. */
static int32_t fe_string_to_i32(const char *text, size_t len)
{
    size_t i = 0u;
    int neg = 0;
    uint64_t acc = 0u;
    int any = 0;
    while (i < len) {
        char c = text[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
            c == '\f' || c == '\v')
            ++i;
        else
            break;
    }
    if (i < len && (text[i] == '+' || text[i] == '-')) {
        neg = text[i] == '-';
        ++i;
    }
    while (i < len && text[i] >= '0' && text[i] <= '9') {
        unsigned d = (unsigned)(text[i] - '0');
        if (acc <= 2147483647ull)
            acc = acc * 10ull + (uint64_t)d;
        any = 1;
        ++i;
    }
    if (!any)
        return 0;
    if (neg) {
        if (acc >= 2147483648ull)
            return INT32_MIN;
        return -(int32_t)acc;
    }
    if (acc > 2147483647ull)
        return INT32_MAX;
    return (int32_t)acc;
}

static int fe_value_text(const T39FeValue *value, char *out, size_t cap,
                         size_t *out_len)
{
    int32_t iv;
    if (value == NULL || out == NULL || out_len == NULL || cap == 0u)
        return 0;
    if (value->type == T39_FE_STRING) {
        if (value->str_len >= cap)
            return 0;
        if (value->str_len != 0u)
            memcpy(out, value->string, value->str_len);
        out[value->str_len] = '\0';
        *out_len = value->str_len;
        return 1;
    }
    if (value->type == T39_FE_MISSING) {
        out[0] = '\0';
        *out_len = 0u;
        return 1;
    }
    if (value->type == T39_FE_BOOL) {
        *out_len = fe_int_text(value->boolean != 0 ? 1 : 0, out, cap);
        return *out_len != 0u;
    }
    if (value->type == T39_FE_NUMBER) {
        if (!fe_trunc_i32(value->number, &iv))
            return 0;
        *out_len = fe_int_text(iv, out, cap);
        return *out_len != 0u;
    }
    return 0;
}

static int fe_concat_texts(const char *a, size_t alen,
                           const char *b, size_t blen,
                           T39FeValue *out)
{
    if (alen >= (size_t)T39_FE_STRING_CAP ||
        blen >= (size_t)T39_FE_STRING_CAP ||
        alen + blen >= (size_t)T39_FE_STRING_CAP)
        return 0;
    t39_fe_value_init(out);
    out->type = T39_FE_STRING;
    out->str_len = alen + blen;
    if (alen != 0u)
        memcpy(out->string, a, alen);
    if (blen != 0u)
        memcpy(out->string + alen, b, blen);
    out->string[alen + blen] = '\0';
    return 1;
}

static int fe_missing_compare_pair(T39FeValue *left, T39FeValue *right)
{
    if (left->type != T39_FE_MISSING && right->type != T39_FE_MISSING)
        return 1;
    if (left->type == T39_FE_MISSING && right->type == T39_FE_MISSING) {
        *left = fe_as_number(left);
        *right = fe_as_number(right);
        return 1;
    }
    if (right->type == T39_FE_MISSING) {
        if (left->type == T39_FE_STRING)
            *right = fe_as_string(right);
        else if (left->type == T39_FE_BOOL) {
            right->type = T39_FE_BOOL;
            right->boolean = 0;
        } else
            *right = fe_as_number(right);
        return 1;
    }
    if (right->type == T39_FE_STRING)
        *left = fe_as_string(left);
    else if (right->type == T39_FE_BOOL) {
        left->type = T39_FE_BOOL;
        left->boolean = 0;
    } else
        *left = fe_as_number(left);
    return 1;
}

static void fe_fail(FeEval *e, T39FeStatus status, size_t pos)
{
    if (e->status == T39_FE_OK) {
        e->status = status;
        e->error_pos = pos;
    }
}

static FeCacheEntry *fe_cache_find(FeEval *e, const char *name)
{
    uint32_t i;
    for (i = 0u; i < e->cache_count; ++i) {
        if (e->cache[i].used && strcmp(e->cache[i].name, name) == 0)
            return &e->cache[i];
    }
    return NULL;
}

static FeCacheEntry *fe_cache_slot(FeEval *e, const char *name)
{
    FeCacheEntry *entry = fe_cache_find(e, name);
    size_t len;
    if (entry != NULL)
        return entry;
    if (e->cache_count >= e->cache_limit)
        return NULL;
    entry = &e->cache[e->cache_count];
    ++e->cache_count;
    memset(entry, 0, sizeof(*entry));
    entry->used = 1;
    len = strlen(name);
    if (len >= sizeof(entry->name))
        return NULL;
    memcpy(entry->name, name, len + 1u);
    return entry;
}

static int fe_load_value_name(FeEval *e, const char *name, T39FeValue *out)
{
    FeCacheEntry *entry;
    T39FeValue tmp;
    int rc;

    entry = fe_cache_find(e, name);
    if (entry != NULL && entry->has_value) {
        ++e->cache_hits;
        fe_copy_value(out, &entry->value);
        return T39_FE_LOOKUP_FOUND;
    }
    if (entry != NULL && entry->has_missing) {
        ++e->cache_hits;
        fe_value_missing(out);
        return T39_FE_LOOKUP_MISSING;
    }

    if (e->host->cache_get != NULL) {
        t39_fe_value_init(&tmp);
        ++e->cache_get_calls;
        rc = e->host->cache_get(e->host->ctx, name, &tmp);
        if (rc != 0) {
            T39FeValue normalized;
            if (rc != 1 || !fe_normalize_value(&tmp, &normalized)) {
                fe_fail(e, T39_FE_ERR_HOST, 0u);
                return T39_FE_LOOKUP_ERROR;
            }
            ++e->cache_hits;
            entry = fe_cache_slot(e, name);
            if (entry != NULL) {
                entry->has_value = 1;
                fe_copy_value(&entry->value, &normalized);
            }
            fe_copy_value(out, &normalized);
            return T39_FE_LOOKUP_FOUND;
        }
    }

    ++e->cache_misses;
    if (e->host->find_var == NULL) {
        fe_fail(e, T39_FE_ERR_HOST, 0u);
        return T39_FE_LOOKUP_ERROR;
    }
    t39_fe_value_init(&tmp);
    ++e->find_var_calls;
    rc = e->host->find_var(e->host->ctx, name, &tmp);
    if (rc == T39_FE_LOOKUP_MISSING) {
        entry = fe_cache_slot(e, name);
        if (entry != NULL)
            entry->has_missing = 1;
        fe_value_missing(out);
        return T39_FE_LOOKUP_MISSING;
    }
    if (rc != T39_FE_LOOKUP_FOUND) {
        fe_fail(e, T39_FE_ERR_HOST, 0u);
        return T39_FE_LOOKUP_ERROR;
    }
    if (!fe_normalize_value(&tmp, out)) {
        fe_fail(e, T39_FE_ERR_HOST, 0u);
        return T39_FE_LOOKUP_ERROR;
    }
    entry = fe_cache_slot(e, name);
    if (entry != NULL) {
        entry->has_value = 1;
        fe_copy_value(&entry->value, out);
    }
    if (e->host->cache_put != NULL) {
        ++e->cache_put_calls;
        e->host->cache_put(e->host->ctx, name, out);
    }
    return T39_FE_LOOKUP_FOUND;
}

static int fe_load_bool_name(FeEval *e, const char *name, int *out_truth)
{
    FeCacheEntry *entry = fe_cache_find(e, name);
    int truth = 0;

    if (entry != NULL && entry->has_bool) {
        ++e->cache_hits;
        *out_truth = entry->bool_value;
        return 1;
    }
    ++e->cache_misses;
    if (e->host->read_bool == NULL) {
        fe_fail(e, T39_FE_ERR_HOST, 0u);
        return 0;
    }
    ++e->read_bool_calls;
    if (!e->host->read_bool(e->host->ctx, name, &truth)) {
        fe_fail(e, T39_FE_ERR_HOST, 0u);
        return 0;
    }
    truth = truth != 0 ? 1 : 0;
    entry = fe_cache_slot(e, name);
    if (entry != NULL) {
        entry->has_bool = 1;
        entry->bool_value = truth;
    }
    *out_truth = truth;
    return 1;
}

static int fe_node_name(FeEval *e, const FeNode *node, char *name)
{
    if (node->len >= (uint32_t)T39_FE_NAME_CAP ||
        (size_t)node->off + (size_t)node->len > (size_t)T39_FE_INPUT_CAP) {
        fe_fail(e, T39_FE_ERR_LIMIT, node->off);
        return 0;
    }
    memcpy(name, e->src + node->off, node->len);
    name[node->len] = '\0';
    return 1;
}

static int fe_decode_string(FeEval *e, const FeNode *node, T39FeValue *out)
{
    size_t i;
    size_t j = 0u;
    t39_fe_value_init(out);
    out->type = T39_FE_STRING;
    for (i = 0u; i < (size_t)node->len; ++i) {
        char c = e->src[node->off + i];
        if (c == '\\') {
            char esc;
            ++i;
            if (i >= (size_t)node->len) {
                fe_fail(e, T39_FE_ERR_SYNTAX, node->off + i);
                return 0;
            }
            esc = e->src[node->off + i];
            if (esc == 'n')
                c = '\n';
            else if (esc == 'r')
                c = '\r';
            else if (esc == 't')
                c = '\t';
            else if (esc == '\\')
                c = '\\';
            else if (esc == '"')
                c = '"';
            else {
                fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off + i);
                return 0;
            }
        }
        if (j >= (size_t)T39_FE_STRING_CAP) {
            fe_fail(e, T39_FE_ERR_VALUE, node->off);
            return 0;
        }
        out->string[j++] = c;
    }
    out->string[j] = '\0';
    out->str_len = j;
    return 1;
}

static int fe_eval_node(FeEval *e, uint32_t index, T39FeValue *out);
static int fe_eval_truth(FeEval *e, uint32_t index, int *out_truth);

static int fe_compare_values(uint8_t op, const T39FeValue *left,
                             const T39FeValue *right, int *out_result)
{
    int order = 0;
    T39FeValue a;
    T39FeValue b;

    if (left->type == T39_FE_MISSING || right->type == T39_FE_MISSING)
        return 0;
    a = fe_as_number(left);
    b = fe_as_number(right);
    if (a.type == T39_FE_STRING && b.type == T39_FE_NUMBER) {
        int32_t si;
        int32_t ni;
        if (op != FE_BIN_EQ && op != FE_BIN_NE)
            return 0; /* mixed ordering is not proven; fail closed */
        if (!fe_trunc_i32(b.number, &ni))
            return 0;
        si = fe_string_to_i32(a.string, a.str_len);
        *out_result = (si == ni) ? (op == FE_BIN_EQ) : (op == FE_BIN_NE);
        return 1;
    }
    if (a.type == T39_FE_NUMBER && b.type == T39_FE_STRING) {
        int32_t ni;
        int32_t si;
        if (op != FE_BIN_EQ && op != FE_BIN_NE)
            return 0;
        if (!fe_trunc_i32(a.number, &ni))
            return 0;
        si = fe_string_to_i32(b.string, b.str_len);
        *out_result = (ni == si) ? (op == FE_BIN_EQ) : (op == FE_BIN_NE);
        return 1;
    }
    if (a.type != b.type) {
        if (op == FE_BIN_EQ) {
            *out_result = 0;
            return 1;
        }
        if (op == FE_BIN_NE) {
            *out_result = 1;
            return 1;
        }
        return 0;
    }
    left = &a;
    right = &b;
    switch (left->type) {
    case T39_FE_NUMBER:
        if (left->number < right->number)
            order = -1;
        else if (left->number > right->number)
            order = 1;
        else
            order = 0;
        break;
    case T39_FE_BOOL:
        if (left->boolean == right->boolean)
            order = 0;
        else
            order = left->boolean ? 1 : -1;
        break;
    case T39_FE_STRING: {
        size_t common = left->str_len < right->str_len
                            ? left->str_len : right->str_len;
        int cmp = common == 0u ? 0
                               : memcmp(left->string, right->string, common);
        if (cmp < 0)
            order = -1;
        else if (cmp > 0)
            order = 1;
        else if (left->str_len < right->str_len)
            order = -1;
        else if (left->str_len > right->str_len)
            order = 1;
        else
            order = 0;
        break;
    }
    default:
        return 0;
    }

    switch (op) {
    case FE_BIN_EQ: *out_result = order == 0; break;
    case FE_BIN_NE: *out_result = order != 0; break;
    case FE_BIN_LT: *out_result = order < 0; break;
    case FE_BIN_GT: *out_result = order > 0; break;
    case FE_BIN_LE: *out_result = order <= 0; break;
    case FE_BIN_GE: *out_result = order >= 0; break;
    default: return 0;
    }
    return 1;
}

static int fe_numeric_binary(uint8_t op, double a, double b, double *out)
{
    double result;
    switch (op) {
    case FE_BIN_ADD:
        result = a + b;
        break;
    case FE_BIN_SUB:
        result = a - b;
        break;
    case FE_BIN_MUL:
        result = a * b;
        break;
    case FE_BIN_DIV:
        if (b == 0.0)
            return 0;
        result = a / b;
        break;
    case FE_BIN_MOD:
        if (b == 0.0)
            return 0;
        result = fmod(a, b);
        break;
    default:
        return 0;
    }
    if (!fe_finite(result))
        return 0;
    *out = result;
    return 1;
}

static int fe_eval_truth(FeEval *e, uint32_t index, int *out_truth)
{
    const FeNode *node;
    if (index >= e->node_count) {
        fe_fail(e, T39_FE_ERR_LIMIT, 0u);
        return 0;
    }
    node = &e->nodes[index];
    if (node->kind == FE_NODE_VAR) {
        char name[T39_FE_NAME_CAP];
        if (!fe_node_name(e, node, name))
            return 0;
        return fe_load_bool_name(e, name, out_truth);
    }
    {
        T39FeValue value;
        if (!fe_eval_node(e, index, &value))
            return 0;
        *out_truth = t39_fe_value_truthy(&value);
        return 1;
    }
}


static int fe_build_path(FeEval *e, uint32_t index, char *out, size_t cap,
                         size_t *used, uint32_t depth)
{
    const FeNode *node;
    if (index >= e->node_count) {
        fe_fail(e, T39_FE_ERR_LIMIT, 0u);
        return 0;
    }
    if (depth >= (uint32_t)T39_FE_DEPTH_CAP) {
        fe_fail(e, T39_FE_ERR_LIMIT, 0u);
        return 0;
    }
    node = &e->nodes[index];
    if (node->kind == FE_NODE_VAR) {
        if ((size_t)node->off + (size_t)node->len > (size_t)T39_FE_INPUT_CAP ||
            *used + (size_t)node->len >= cap) {
            fe_fail(e, T39_FE_ERR_LIMIT, node->off);
            return 0;
        }
        memcpy(out + *used, e->src + node->off, node->len);
        *used += node->len;
        out[*used] = '\0';
        return 1;
    }
    if (node->kind == FE_NODE_INDEX) {
        T39FeValue iv;
        double d;
        long long n;
        char digits[24];
        size_t nd = 0u;
        if (!fe_build_path(e, node->a, out, cap, used, depth + 1u))
            return 0;
        if (!fe_eval_node(e, node->b, &iv))
            return 0;
        iv = fe_as_number(&iv);
        if (iv.type != T39_FE_NUMBER || !fe_finite(iv.number) ||
            iv.number < 0.0 || iv.number > 2147483647.0) {
            fe_fail(e, T39_FE_ERR_TYPE, node->off);
            return 0;
        }
        d = iv.number;
        n = (long long)d;
        if ((double)n != d) {
            fe_fail(e, T39_FE_ERR_VALUE, node->off);
            return 0;
        }
        if (*used + 3u >= cap) {
            fe_fail(e, T39_FE_ERR_LIMIT, node->off);
            return 0;
        }
        out[(*used)++] = '[';
        do {
            digits[nd++] = (char)('0' + (n % 10));
            n /= 10;
        } while (n > 0 && nd < sizeof(digits));
        if (*used + nd + 1u >= cap) {
            fe_fail(e, T39_FE_ERR_LIMIT, node->off);
            return 0;
        }
        while (nd > 0u)
            out[(*used)++] = digits[--nd];
        out[(*used)++] = ']';
        out[*used] = '\0';
        return 1;
    }
    fe_fail(e, T39_FE_ERR_TYPE, node->off);
    return 0;
}

static size_t fe_mbs_chars(const char *s, size_t len)
{
    size_t i = 0u, count = 0u;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        ++count;
        if (c >= 0x81u && i + 1u < len)
            i += 2u;
        else
            ++i;
    }
    return count;
}

static int fe_format_append(char *dst, size_t cap, size_t *used,
                            const char *src, size_t len)
{
    if (*used >= cap || len >= cap - *used)
        return 0;
    if (len != 0u)
        memcpy(dst + *used, src, len);
    *used += len;
    dst[*used] = '\0';
    return 1;
}

static int fe_format_int_append(char *dst, size_t cap, size_t *used,
                                int32_t value, unsigned width, int zero_pad)
{
    char num[16];
    char sign = 0;
    const char *digits = num;
    size_t nlen = fe_int_text(value, num, sizeof(num));
    size_t dlen;
    size_t pad;
    if (nlen == 0u)
        return 0;
    if (num[0] == '-') {
        sign = '-';
        digits = num + 1;
        dlen = nlen - 1u;
    } else {
        dlen = nlen;
    }
    pad = ((size_t)width > dlen + (sign ? 1u : 0u))
              ? (size_t)width - dlen - (sign ? 1u : 0u) : 0u;
    if (*used + (sign ? 1u : 0u) + pad + dlen >= cap)
        return 0;
    if (sign)
        dst[(*used)++] = sign;
    while (pad-- > 0u)
        dst[(*used)++] = zero_pad ? '0' : ' ';
    memcpy(dst + *used, digits, dlen);
    *used += dlen;
    dst[*used] = '\0';
    return 1;
}

static int fe_format_string_call(FeEval *e, const FeNode *node,
                                 T39FeValue *out)
{
    T39FeValue fmt;
    T39FeValue args[2];
    uint32_t arg_nodes[2];
    uint32_t provided = node->argc > 0u ? (uint32_t)node->argc - 1u : 0u;
    uint32_t used_args = 0u;
    uint32_t i;
    char buf[T39_FE_STRING_CAP];
    size_t used = 0u;
    if (provided > 2u) {
        fe_fail(e, T39_FE_ERR_LIMIT, node->off);
        return 0;
    }
    if (!fe_eval_node(e, node->a, &fmt))
        return 0;
    if (fmt.type == T39_FE_MISSING) {
        if (provided != 0u) {
            fe_fail(e, T39_FE_ERR_TYPE, node->off);
            return 0;
        }
        t39_fe_value_init(out);
        out->type = T39_FE_STRING;
        out->str_len = 0u;
        out->string[0] = '\0';
        return 1;
    }
    if (fmt.type != T39_FE_STRING) {
        fe_fail(e, T39_FE_ERR_TYPE, node->off);
        return 0;
    }
    arg_nodes[0] = node->b;
    arg_nodes[1] = node->c;
    for (i = 0u; i < provided; ++i)
        t39_fe_value_init(&args[i]);
    i = 0u;
    while (i < fmt.str_len) {
        unsigned char c = (unsigned char)fmt.string[i++];
        if (c != (unsigned char)'%') {
            if (!fe_format_append(buf, sizeof(buf), &used, (char *)&c, 1u)) {
                fe_fail(e, T39_FE_ERR_VALUE, node->off);
                return 0;
            }
            continue;
        }
        if (i >= fmt.str_len) {
            fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
            return 0;
        }
        if (fmt.string[i] == '%') {
            char pct = '%';
            ++i;
            if (!fe_format_append(buf, sizeof(buf), &used, &pct, 1u)) {
                fe_fail(e, T39_FE_ERR_VALUE, node->off);
                return 0;
            }
            continue;
        }
        {
            int zero_pad = 0;
            unsigned width = 0u;
            char conv;
            T39FeValue av;
            if (fmt.string[i] == '0') {
                zero_pad = 1;
                ++i;
            }
            while (i < fmt.str_len && fmt.string[i] >= '0' &&
                   fmt.string[i] <= '9') {
                width = width * 10u + (unsigned)(fmt.string[i] - '0');
                if (width > 16u) {
                    fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
                    return 0;
                }
                ++i;
            }
            if (i >= fmt.str_len) {
                fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
                return 0;
            }
            conv = fmt.string[i++];
            if (used_args >= provided || arg_nodes[used_args] == UINT32_MAX) {
                fe_fail(e, T39_FE_ERR_TYPE, node->off);
                return 0;
            }
            if (!fe_eval_node(e, arg_nodes[used_args], &av))
                return 0;
            ++used_args;
            if (conv == 'd') {
                T39FeValue an = fe_as_number(&av);
                int32_t iv;
                if (an.type != T39_FE_NUMBER) {
                    fe_fail(e, T39_FE_ERR_TYPE, node->off);
                    return 0;
                }
                if (!fe_trunc_i32(an.number, &iv)) {
                    fe_fail(e, T39_FE_ERR_VALUE, node->off);
                    return 0;
                }
                if (!fe_format_int_append(buf, sizeof(buf), &used, iv,
                                          width, zero_pad)) {
                    fe_fail(e, T39_FE_ERR_VALUE, node->off);
                    return 0;
                }
            } else if (conv == 's') {
                if (width != 0u) {
                    fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
                    return 0;
                }
                if (av.type == T39_FE_MISSING) {
                    if (!fe_format_append(buf, sizeof(buf), &used, "", 0u)) {
                        fe_fail(e, T39_FE_ERR_VALUE, node->off);
                        return 0;
                    }
                } else if (av.type == T39_FE_STRING) {
                    if (!fe_format_append(buf, sizeof(buf), &used,
                                          av.string, av.str_len)) {
                        fe_fail(e, T39_FE_ERR_VALUE, node->off);
                        return 0;
                    }
                } else {
                    fe_fail(e, T39_FE_ERR_TYPE, node->off);
                    return 0;
                }
            } else {
                fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
                return 0;
            }
        }
    }
    if (used_args != provided) {
        fe_fail(e, T39_FE_ERR_TYPE, node->off);
        return 0;
    }
    return t39_fe_value_string(out, buf, used);
}

static int fe_eval_call(FeEval *e, const FeNode *node, T39FeValue *out)
{
    if (node->op == FE_CALL_STRSTR) {
        T39FeValue hay, needle;
        size_t i, limit;
        if (!fe_eval_node(e, node->a, &hay) ||
            !fe_eval_node(e, node->b, &needle))
            return 0;
        hay = fe_as_string(&hay);
        needle = fe_as_string(&needle);
        if (hay.type != T39_FE_STRING || needle.type != T39_FE_STRING) {
            fe_fail(e, T39_FE_ERR_TYPE, node->off);
            return 0;
        }
        if (hay.str_len == 0u || needle.str_len == 0u ||
            needle.str_len > hay.str_len) {
            t39_fe_value_number(out, 0.0);
            return 1;
        }
        limit = hay.str_len - needle.str_len;
        for (i = 0u; i <= limit; ++i) {
            if (memcmp(hay.string + i, needle.string, needle.str_len) == 0) {
                t39_fe_value_number(
                    out, (double)(fe_mbs_chars(hay.string, i) + 1u));
                return 1;
            }
        }
        t39_fe_value_number(out, 0.0);
        return 1;
    }
    if (node->op == FE_CALL_COUNT) {
        char path[256];
        size_t used = 0u;
        uint32_t len = 0u;
        const FeNode *arg = &e->nodes[node->a];
        if (arg->kind != FE_NODE_VAR && arg->kind != FE_NODE_INDEX) {
            fe_fail(e, T39_FE_ERR_TYPE, node->off);
            return 0;
        }
        if (!fe_build_path(e, node->a, path, sizeof(path), &used, 0u))
            return 0;
        if (e->host->array_count == NULL) {
            fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
            return 0;
        }
        if (!e->host->array_count(e->host->ctx, path, &len)) {
            fe_fail(e, T39_FE_ERR_HOST, node->off);
            return 0;
        }
        t39_fe_value_number(out, (double)len);
        return 1;
    }
    if (node->op == FE_CALL_VARIABLE_VALUE) {
        T39FeValue sigil, name, tmp;
        char full[T39_FE_NAME_CAP];
        size_t full_len;
        if (node->b == UINT32_MAX) {
            fe_fail(e, T39_FE_ERR_SYNTAX, node->off);
            return 0;
        }
        if (!fe_eval_node(e, node->a, &sigil) ||
            !fe_eval_node(e, node->b, &name))
            return 0;
        if (sigil.type != T39_FE_STRING || sigil.str_len != 1u ||
            (sigil.string[0] != '#' && sigil.string[0] != '$')) {
            fe_fail(e, T39_FE_ERR_TYPE, node->off);
            return 0;
        }
        if (name.type != T39_FE_STRING) {
            fe_fail(e, T39_FE_ERR_TYPE, node->off);
            return 0;
        }
        full_len = 1u + name.str_len;
        if (full_len >= sizeof(full)) {
            fe_fail(e, T39_FE_ERR_LIMIT, node->off);
            return 0;
        }
        full[0] = sigil.string[0];
        if (name.str_len != 0u)
            memcpy(full + 1u, name.string, name.str_len);
        full[full_len] = '\0';
        if (e->host->find_var != NULL) {
            int lr;
            t39_fe_value_init(&tmp);
            ++e->find_var_calls;
            lr = e->host->find_var(e->host->ctx, full, &tmp);
            if (lr == T39_FE_LOOKUP_FOUND) {
                if (!fe_normalize_value(&tmp, out)) {
                    fe_fail(e, T39_FE_ERR_HOST, node->off);
                    return 0;
                }
                return 1;
            }
            if (lr != T39_FE_LOOKUP_MISSING) {
                fe_fail(e, T39_FE_ERR_HOST, node->off);
                return 0;
            }
        }
        if (node->c != UINT32_MAX)
            return fe_eval_node(e, node->c, out);
        t39_fe_value_bool(out, 0);
        return 1;
    }
    if (node->op == FE_CALL_EXIST_SAVE) {
        T39FeValue arg;
        int exists = -1;
        int32_t slot;
        if (node->b != UINT32_MAX) {
            fe_fail(e, T39_FE_ERR_SYNTAX, node->off);
            return 0;
        }
        if (!fe_eval_node(e, node->a, &arg))
            return 0;
        if (arg.type != T39_FE_NUMBER) {
            fe_fail(e, T39_FE_ERR_TYPE, node->off);
            return 0;
        }
        if (!fe_finite(arg.number) || arg.number < 0.0 ||
            arg.number > 2147483647.0) {
            fe_fail(e, T39_FE_ERR_VALUE, node->off);
            return 0;
        }
        slot = (int32_t)arg.number;
        if ((double)slot != arg.number) {
            fe_fail(e, T39_FE_ERR_VALUE, node->off);
            return 0;
        }
        if (e->host->exist_save == NULL) {
            fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
            return 0;
        }
        if (!e->host->exist_save(e->host->ctx, slot, &exists) ||
            (exists != 0 && exists != 1)) {
            fe_fail(e, T39_FE_ERR_HOST, node->off);
            return 0;
        }
        t39_fe_value_number(out, exists ? 1.0 : 0.0);
        return 1;
    }
    if (node->op == FE_CALL_STRLEN) {
        T39FeValue arg;
        if (!fe_eval_node(e, node->a, &arg))
            return 0;
        if (arg.type == T39_FE_MISSING) {
            t39_fe_value_number(out, 0.0);
            return 1;
        }
        if (arg.type != T39_FE_STRING) {
            fe_fail(e, T39_FE_ERR_TYPE, node->off);
            return 0;
        }
        t39_fe_value_number(out, (double)arg.str_len);
        return 1;
    }
    if (node->op == FE_CALL_INTEGER) {
        T39FeValue arg;
        T39FeValue num;
        int32_t iv;
        if (!fe_eval_node(e, node->a, &arg))
            return 0;
        num = fe_as_number(&arg);
        if (num.type != T39_FE_NUMBER) {
            fe_fail(e, T39_FE_ERR_TYPE, node->off);
            return 0;
        }
        if (!fe_trunc_i32(num.number, &iv)) {
            fe_fail(e, T39_FE_ERR_VALUE, node->off);
            return 0;
        }
        t39_fe_value_number(out, (double)iv);
        return 1;
    }
    if (node->op == FE_CALL_STRING)
        return fe_format_string_call(e, node, out);
    if (node->op == FE_CALL_TIME) {
        double seconds = 0.0;
        if (node->a != UINT32_MAX) {
            T39FeValue discard;
            if (!fe_eval_node(e, node->a, &discard))
                return 0;
        }
        if (e->host->time_now == NULL) {
            fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
            return 0;
        }
        if (!e->host->time_now(e->host->ctx, &seconds)) {
            fe_fail(e, T39_FE_ERR_HOST, node->off);
            return 0;
        }
        if (!fe_finite(seconds)) {
            fe_fail(e, T39_FE_ERR_VALUE, node->off);
            return 0;
        }
        t39_fe_value_number(out, seconds);
        return 1;
    }
    if (node->op == FE_CALL_MODULE_FILENAME) {
        double arg = 0.0;
        double result = 0.0;
        if (node->a != UINT32_MAX) {
            T39FeValue av;
            if (!fe_eval_node(e, node->a, &av))
                return 0;
            av = fe_as_number(&av);
            if (av.type != T39_FE_NUMBER) {
                fe_fail(e, T39_FE_ERR_TYPE, node->off);
                return 0;
            }
            if (!fe_finite(av.number)) {
                fe_fail(e, T39_FE_ERR_VALUE, node->off);
                return 0;
            }
            arg = av.number;
        }
        if (e->host->module_file_name == NULL) {
            fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
            return 0;
        }
        if (!e->host->module_file_name(e->host->ctx, arg, &result)) {
            fe_fail(e, T39_FE_ERR_HOST, node->off);
            return 0;
        }
        if (!fe_finite(result)) {
            fe_fail(e, T39_FE_ERR_VALUE, node->off);
            return 0;
        }
        t39_fe_value_number(out, result);
        return 1;
    }
    if (node->op == FE_CALL_RANDOM) {
        T39FeValue arg;
        T39FeValue num;
        double max_value;
        double result = 0.0;
        if (!fe_eval_node(e, node->a, &arg))
            return 0;
        num = fe_as_number(&arg);
        if (num.type != T39_FE_NUMBER) {
            fe_fail(e, T39_FE_ERR_TYPE, node->off);
            return 0;
        }
        max_value = num.number;
        if (!fe_finite(max_value)) {
            fe_fail(e, T39_FE_ERR_VALUE, node->off);
            return 0;
        }
        if (max_value == 0.0) {
            t39_fe_value_number(out, 0.0);
            return 1;
        }
        if (e->host->random_max == NULL) {
            fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
            return 0;
        }
        if (!e->host->random_max(e->host->ctx, max_value, &result)) {
            fe_fail(e, T39_FE_ERR_HOST, node->off);
            return 0;
        }
        if (!fe_finite(result)) {
            fe_fail(e, T39_FE_ERR_VALUE, node->off);
            return 0;
        }
        t39_fe_value_number(out, result);
        return 1;
    }
    if (node->op == FE_CALL_PASSAGE_TIME) {
        const FeNode *arg_node = &e->nodes[node->a];
        T39FeValue arg;
        char name[T39_FE_NAME_CAP];
        double result = 0.0;
        if (!fe_eval_node(e, node->a, &arg))
            return 0;
        if (arg_node->kind != FE_NODE_VAR) {
            fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
            return 0;
        }
        if (!fe_node_name(e, arg_node, name))
            return 0;
        if (e->host->passage_time == NULL) {
            fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
            return 0;
        }
        if (!e->host->passage_time(e->host->ctx, name, &result)) {
            fe_fail(e, T39_FE_ERR_HOST, node->off);
            return 0;
        }
        if (!fe_finite(result)) {
            fe_fail(e, T39_FE_ERR_VALUE, node->off);
            return 0;
        }
        t39_fe_value_number(out, result);
        return 1;
    }
    fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
    return 0;
}


static int fe_eval_node(FeEval *e, uint32_t index, T39FeValue *out)
{
    const FeNode *node;
    if (index >= e->node_count) {
        fe_fail(e, T39_FE_ERR_LIMIT, 0u);
        return 0;
    }
    node = &e->nodes[index];
    switch (node->kind) {
    case FE_NODE_NUM:
        t39_fe_value_number(out, node->number);
        return 1;
    case FE_NODE_BOOL:
        t39_fe_value_bool(out, node->a != 0u);
        return 1;
    case FE_NODE_STRING:
        return fe_decode_string(e, node, out);
    case FE_NODE_VAR: {
        char name[T39_FE_NAME_CAP];
        int lr;
        if (!fe_node_name(e, node, name))
            return 0;
        lr = fe_load_value_name(e, name, out);
        return lr != T39_FE_LOOKUP_ERROR;
    }
    case FE_NODE_UNARY: {
        T39FeValue child;
        if (node->op == FE_UNARY_NOT) {
            int truth = 0;
            if (!fe_eval_truth(e, node->a, &truth))
                return 0;
            t39_fe_value_bool(out, !truth);
            return 1;
        }
        if (!fe_eval_node(e, node->a, &child))
            return 0;
        child = fe_as_number(&child);
        if (child.type != T39_FE_NUMBER) {
            fe_fail(e, T39_FE_ERR_TYPE, node->off);
            return 0;
        }
        t39_fe_value_number(out, node->op == FE_UNARY_NEG
                                     ? -child.number : child.number);
        if (!fe_finite(out->number)) {
            fe_fail(e, T39_FE_ERR_VALUE, node->off);
            return 0;
        }
        return 1;
    }
    case FE_NODE_BINARY: {
        T39FeValue left;
        T39FeValue right;
        int truth = 0;

        if (node->op == FE_BIN_AND) {
            if (!fe_eval_truth(e, node->a, &truth))
                return 0;
            if (!truth) {
                t39_fe_value_bool(out, 0);
                return 1;
            }
            if (!fe_eval_truth(e, node->b, &truth))
                return 0;
            t39_fe_value_bool(out, truth);
            return 1;
        }
        if (node->op == FE_BIN_OR) {
            if (!fe_eval_truth(e, node->a, &truth))
                return 0;
            if (truth) {
                t39_fe_value_bool(out, 1);
                return 1;
            }
            if (!fe_eval_truth(e, node->b, &truth))
                return 0;
            t39_fe_value_bool(out, truth);
            return 1;
        }

        if (!fe_eval_node(e, node->a, &left))
            return 0;
        if (!fe_eval_node(e, node->b, &right))
            return 0;

        if (node->op == FE_BIN_ADD &&
            (left.type == T39_FE_STRING || right.type == T39_FE_STRING)) {
            char abuf[T39_FE_STRING_CAP];
            char bbuf[T39_FE_STRING_CAP];
            size_t alen = 0u, blen = 0u;
            T39FeValue concatenated;
            if (!fe_value_text(&left, abuf, sizeof(abuf), &alen)) {
                fe_fail(e, T39_FE_ERR_VALUE, node->off);
                return 0;
            }
            if (!fe_value_text(&right, bbuf, sizeof(bbuf), &blen)) {
                fe_fail(e, T39_FE_ERR_VALUE, node->off);
                return 0;
            }
            if (!fe_concat_texts(abuf, alen, bbuf, blen, &concatenated)) {
                fe_fail(e, T39_FE_ERR_VALUE, node->off);
                return 0;
            }
            fe_copy_value(out, &concatenated);
            return 1;
        }
        if (node->op == FE_BIN_ADD || node->op == FE_BIN_SUB ||
            node->op == FE_BIN_MUL || node->op == FE_BIN_DIV ||
            node->op == FE_BIN_MOD) {
            T39FeValue a = fe_as_number(&left);
            T39FeValue b = fe_as_number(&right);
            double value = 0.0;
            if (a.type != T39_FE_NUMBER || b.type != T39_FE_NUMBER) {
                fe_fail(e, T39_FE_ERR_TYPE, node->off);
                return 0;
            }
            if (!fe_numeric_binary(node->op, a.number, b.number,
                                   &value)) {
                fe_fail(e, T39_FE_ERR_VALUE, node->off);
                return 0;
            }
            t39_fe_value_number(out, value);
            return 1;
        }

        {
            T39FeValue a = left;
            T39FeValue b = right;
            int result = 0;
            if (a.type == T39_FE_MISSING || b.type == T39_FE_MISSING) {
                if (!fe_missing_compare_pair(&a, &b)) {
                    fe_fail(e, T39_FE_ERR_TYPE, node->off);
                    return 0;
                }
            }
            if (!fe_compare_values(node->op, &a, &b, &result)) {
                fe_fail(e, T39_FE_ERR_TYPE, node->off);
                return 0;
            }
            t39_fe_value_bool(out, result);
            return 1;
        }
    }
    case FE_NODE_CALL:
        return fe_eval_call(e, node, out);
    case FE_NODE_INDEX: {
        char path[FE_PATH_CAP];
        size_t used = 0u;
        T39FeValue tmp;
        int lr;
        if (!fe_build_path(e, index, path, sizeof(path), &used, 0u))
            return 0;
        if (e->host->array_get == NULL) {
            fe_fail(e, T39_FE_ERR_UNSUPPORTED, node->off);
            return 0;
        }
        t39_fe_value_init(&tmp);
        lr = e->host->array_get(e->host->ctx, path, &tmp);
        if (lr == T39_FE_LOOKUP_MISSING) {
            fe_value_missing(out);
            return 1;
        }
        if (lr != T39_FE_LOOKUP_FOUND || !fe_normalize_value(&tmp, out)) {
            fe_fail(e, T39_FE_ERR_HOST, node->off);
            return 0;
        }
        return 1;
    }
    default:
        fe_fail(e, T39_FE_ERR_SYNTAX, 0u);
        return 0;
    }
}

static int fe_statement_target_name(FeEval *e, const FeParsedStmt *st,
                                    char *name)
{
    if (st->target_len >= (uint32_t)T39_FE_NAME_CAP ||
        (size_t)st->target_off + (size_t)st->target_len >
            (size_t)T39_FE_INPUT_CAP) {
        fe_fail(e, T39_FE_ERR_LIMIT, st->target_off);
        return 0;
    }
    memcpy(name, e->src + st->target_off, st->target_len);
    name[st->target_len] = '\0';
    return 1;
}

static int fe_set_pending_num(FeEval *e, const char *target, double value)
{
    if (e->host->set_num == NULL) {
        fe_fail(e, T39_FE_ERR_HOST, 0u);
        return 0;
    }
    if (e->pending.kind != FE_PENDING_NONE) {
        fe_fail(e, T39_FE_ERR_UNSUPPORTED, 0u);
        return 0;
    }
    e->pending.kind = FE_PENDING_SET_NUM;
    memcpy(e->pending.target, target, strlen(target) + 1u);
    t39_fe_value_init(&e->pending.value);
    e->pending.value.type = T39_FE_NUMBER;
    e->pending.value.number = value;
    return 1;
}

static int fe_set_pending_str(FeEval *e, const char *target,
                              const T39FeValue *value)
{
    if (e->host->set_str == NULL) {
        fe_fail(e, T39_FE_ERR_HOST, 0u);
        return 0;
    }
    if (e->pending.kind != FE_PENDING_NONE) {
        fe_fail(e, T39_FE_ERR_UNSUPPORTED, 0u);
        return 0;
    }
    e->pending.kind = FE_PENDING_SET_STR;
    memcpy(e->pending.target, target, strlen(target) + 1u);
    fe_copy_value(&e->pending.value, value);
    return 1;
}

static int fe_set_pending_copy(FeEval *e, const char *target,
                               const char *source)
{
    if (e->host->copy_var == NULL) {
        fe_fail(e, T39_FE_ERR_HOST, 0u);
        return 0;
    }
    if (e->pending.kind != FE_PENDING_NONE) {
        fe_fail(e, T39_FE_ERR_UNSUPPORTED, 0u);
        return 0;
    }
    e->pending.kind = FE_PENDING_COPY;
    memcpy(e->pending.target, target, strlen(target) + 1u);
    memcpy(e->pending.source, source, strlen(source) + 1u);
    return 1;
}

static int fe_target_is_indexed(const FeParsedStmt *st)
{
    return st->target_node != UINT32_MAX;
}

static int fe_target_path(FeEval *e, const FeParsedStmt *st,
                          char *path, size_t cap)
{
    if (!fe_target_is_indexed(st))
        return fe_statement_target_name(e, st, path);
    {
        size_t used = 0u;
        if (cap == 0u)
            return 0;
        return fe_build_path(e, st->target_node, path, cap, &used, 0u);
    }
}

static int fe_set_pending_array(FeEval *e, const char *path,
                                const T39FeValue *value)
{
    size_t len;
    if (e->host->array_set == NULL) {
        fe_fail(e, T39_FE_ERR_HOST, 0u);
        return 0;
    }
    if (e->pending.kind != FE_PENDING_NONE) {
        fe_fail(e, T39_FE_ERR_UNSUPPORTED, 0u);
        return 0;
    }
    len = strlen(path);
    if (len == 0u || len >= (size_t)FE_PATH_CAP) {
        fe_fail(e, T39_FE_ERR_LIMIT, 0u);
        return 0;
    }
    e->pending.kind = FE_PENDING_ARRAY_SET;
    memcpy(e->pending.path, path, len + 1u);
    fe_copy_value(&e->pending.value, value);
    return 1;
}

static int fe_read_target_value(FeEval *e, const FeParsedStmt *st,
                                const char *path, T39FeValue *out)
{
    if (!fe_target_is_indexed(st)) {
        int lr = fe_load_value_name(e, path, out);
        if (lr == T39_FE_LOOKUP_FOUND)
            return 1;
        if (lr == T39_FE_LOOKUP_MISSING) {
            fe_fail(e, T39_FE_ERR_HOST, st->target_off);
            return 0;
        }
        return 0;
    }
    {
        T39FeValue tmp;
        int lr;
        if (e->host->array_get == NULL) {
            fe_fail(e, T39_FE_ERR_UNSUPPORTED, st->target_off);
            return 0;
        }
        t39_fe_value_init(&tmp);
        lr = e->host->array_get(e->host->ctx, path, &tmp);
        if (lr == T39_FE_LOOKUP_MISSING) {
            fe_fail(e, T39_FE_ERR_HOST, st->target_off);
            return 0;
        }
        if (lr != T39_FE_LOOKUP_FOUND || !fe_normalize_value(&tmp, out)) {
            fe_fail(e, T39_FE_ERR_HOST, st->target_off);
            return 0;
        }
        return 1;
    }
}

static int fe_prepare_assign_value(FeEval *e, const T39FeValue *in,
                                   T39FeValue *stored, T39FeValue *result,
                                   size_t err_pos)
{
    (void)e;
    t39_fe_value_init(stored);
    if (in->type == T39_FE_MISSING) {
        t39_fe_value_number(stored, 0.0);
        t39_fe_value_number(result, 0.0);
        return 1;
    }
    if (in->type == T39_FE_BOOL) {
        t39_fe_value_number(stored, in->boolean != 0 ? 1.0 : 0.0);
        fe_copy_value(result, in);
        return 1;
    }
    if (in->type == T39_FE_NUMBER) {
        if (!fe_finite(in->number)) {
            fe_fail(e, T39_FE_ERR_VALUE, err_pos);
            return 0;
        }
        fe_copy_value(stored, in);
        fe_copy_value(result, in);
        return 1;
    }
    if (in->type == T39_FE_STRING) {
        if (in->str_len >= (size_t)T39_FE_STRING_CAP) {
            fe_fail(e, T39_FE_ERR_VALUE, err_pos);
            return 0;
        }
        fe_copy_value(stored, in);
        fe_copy_value(result, in);
        return 1;
    }
    fe_fail(e, T39_FE_ERR_TYPE, err_pos);
    return 0;
}

static int fe_plan_statement(FeEval *e, const FeParsedStmt *st,
                             T39FeValue *out_value)
{
    char target[FE_PATH_CAP];
    int indexed = fe_target_is_indexed(st);
    int is_inc = 0;

    if (st->action == FE_ACT_EXPR) {
        return fe_eval_node(e, st->rhs, out_value);
    }
    if (!fe_target_path(e, st, target, sizeof(target)))
        return 0;

    if (st->action == FE_ACT_SET) {
        const FeNode *rhs = &e->nodes[st->rhs];
        if (!indexed && rhs->kind == FE_NODE_VAR) {
            char source[T39_FE_NAME_CAP];
            T39FeValue source_value;
            if (!fe_node_name(e, rhs, source))
                return 0;
            if (!fe_eval_node(e, st->rhs, &source_value))
                return 0;
            if (source_value.type == T39_FE_MISSING) {
                if (!fe_set_pending_num(e, target, 0.0))
                    return 0;
                t39_fe_value_number(out_value, 0.0);
                return 1;
            }
            if (!fe_set_pending_copy(e, target, source))
                return 0;
            fe_copy_value(out_value, &source_value);
            return 1;
        }
        {
            T39FeValue value;
            T39FeValue stored;
            T39FeValue result;
            if (!fe_eval_node(e, st->rhs, &value))
                return 0;
            if (!fe_prepare_assign_value(e, &value, &stored, &result,
                                         rhs->off))
                return 0;
            if (indexed) {
                if (!fe_set_pending_array(e, target, &stored))
                    return 0;
            } else if (stored.type == T39_FE_NUMBER) {
                if (!fe_set_pending_num(e, target, stored.number))
                    return 0;
            } else if (stored.type == T39_FE_STRING) {
                if (!fe_set_pending_str(e, target, &stored))
                    return 0;
            } else {
                fe_fail(e, T39_FE_ERR_TYPE, rhs->off);
                return 0;
            }
            fe_copy_value(out_value, &result);
            return 1;
        }
    }

    if (st->action == FE_ACT_ADD || st->action == FE_ACT_SUB ||
        st->action == FE_ACT_MUL || st->action == FE_ACT_DIV) {
        T39FeValue old_value;
        T39FeValue rhs_value;
        T39FeValue new_value;
        double new_number = 0.0;
        uint8_t op = FE_BIN_ADD;

        if (!fe_read_target_value(e, st, target, &old_value))
            return 0;
        if (!fe_eval_node(e, st->rhs, &rhs_value))
            return 0;
        if (st->action == FE_ACT_ADD &&
            (old_value.type == T39_FE_STRING ||
             rhs_value.type == T39_FE_STRING)) {
            char abuf[T39_FE_STRING_CAP];
            char bbuf[T39_FE_STRING_CAP];
            size_t alen = 0u, blen = 0u;
            if (!fe_value_text(&old_value, abuf, sizeof(abuf), &alen)) {
                fe_fail(e, T39_FE_ERR_VALUE, st->target_off);
                return 0;
            }
            if (!fe_value_text(&rhs_value, bbuf, sizeof(bbuf), &blen)) {
                fe_fail(e, T39_FE_ERR_VALUE, e->nodes[st->rhs].off);
                return 0;
            }
            if (!fe_concat_texts(abuf, alen, bbuf, blen, &new_value)) {
                fe_fail(e, T39_FE_ERR_VALUE, st->target_off);
                return 0;
            }
            if (indexed) {
                if (!fe_set_pending_array(e, target, &new_value))
                    return 0;
            } else if (!fe_set_pending_str(e, target, &new_value)) {
                return 0;
            }
            fe_copy_value(out_value, &new_value);
            return 1;
        }
        {
            T39FeValue old_num = fe_as_number(&old_value);
            T39FeValue rhs_num = fe_as_number(&rhs_value);
            if (old_num.type != T39_FE_NUMBER) {
                fe_fail(e, T39_FE_ERR_TYPE, st->target_off);
                return 0;
            }
            if (rhs_num.type != T39_FE_NUMBER) {
                fe_fail(e, T39_FE_ERR_TYPE, e->nodes[st->rhs].off);
                return 0;
            }
            if (st->action == FE_ACT_ADD)
                op = FE_BIN_ADD;
            else if (st->action == FE_ACT_SUB)
                op = FE_BIN_SUB;
            else if (st->action == FE_ACT_MUL)
                op = FE_BIN_MUL;
            else
                op = FE_BIN_DIV;
            if (!fe_numeric_binary(op, old_num.number, rhs_num.number,
                                   &new_number)) {
                fe_fail(e, T39_FE_ERR_VALUE, st->target_off);
                return 0;
            }
        }
        t39_fe_value_number(&new_value, new_number);
        if (indexed) {
            if (!fe_set_pending_array(e, target, &new_value))
                return 0;
        } else if (!fe_set_pending_num(e, target, new_number)) {
            return 0;
        }
        fe_copy_value(out_value, &new_value);
        return 1;
    }

    if (st->action == FE_ACT_PRE_INC || st->action == FE_ACT_PRE_DEC ||
        st->action == FE_ACT_POST_INC || st->action == FE_ACT_POST_DEC) {
        T39FeValue old_value;
        T39FeValue new_value;
        double new_number;
        is_inc = (st->action == FE_ACT_PRE_INC ||
                  st->action == FE_ACT_POST_INC);
        if (!fe_read_target_value(e, st, target, &old_value))
            return 0;
        if (old_value.type != T39_FE_NUMBER) {
            fe_fail(e, T39_FE_ERR_TYPE, st->target_off);
            return 0;
        }
        new_number = old_value.number + (is_inc ? 1.0 : -1.0);
        if (!fe_finite(new_number)) {
            fe_fail(e, T39_FE_ERR_VALUE, st->target_off);
            return 0;
        }
        t39_fe_value_number(&new_value, new_number);
        if (indexed) {
            if (!fe_set_pending_array(e, target, &new_value))
                return 0;
        } else if (!fe_set_pending_num(e, target, new_number)) {
            return 0;
        }
        if (st->action == FE_ACT_PRE_INC || st->action == FE_ACT_PRE_DEC)
            t39_fe_value_number(out_value, new_number);
        else
            t39_fe_value_number(out_value, old_value.number);
        return 1;
    }

    fe_fail(e, T39_FE_ERR_UNSUPPORTED, 0u);
    return 0;
}

static int fe_commit_pending(FeEval *e)
{
    if (e->pending.kind == FE_PENDING_NONE)
        return 1;
    switch (e->pending.kind) {
    case FE_PENDING_SET_NUM:
        ++e->write_calls;
        if (!e->host->set_num(e->host->ctx, e->pending.target,
                              e->pending.value.number)) {
            fe_fail(e, T39_FE_ERR_WRITE, 0u);
            return 0;
        }
        return 1;
    case FE_PENDING_SET_STR:
        ++e->write_calls;
        if (!e->host->set_str(e->host->ctx, e->pending.target,
                              e->pending.value.string,
                              e->pending.value.str_len)) {
            fe_fail(e, T39_FE_ERR_WRITE, 0u);
            return 0;
        }
        return 1;
    case FE_PENDING_COPY:
        ++e->write_calls;
        if (!e->host->copy_var(e->host->ctx, e->pending.target,
                               e->pending.source)) {
            fe_fail(e, T39_FE_ERR_WRITE, 0u);
            return 0;
        }
        return 1;
    case FE_PENDING_ARRAY_SET:
        ++e->write_calls;
        if (!e->host->array_set(e->host->ctx, e->pending.path,
                                &e->pending.value)) {
            fe_fail(e, T39_FE_ERR_WRITE, 0u);
            return 0;
        }
        return 1;
    default:
        fe_fail(e, T39_FE_ERR_UNSUPPORTED, 0u);
        return 0;
    }
}

static void fe_publish(const FeParser *p, const FeEval *e,
                       T39FeResult *result)
{
    uint32_t i;
    result->nodes = p->node_count;
    for (i = 0u; i < (uint32_t)T39_FE_CALLEE_CAP; ++i)
        result->call_name[i] = p->call_name[i];
    if (e != NULL) {
        result->cache_hits = e->cache_hits;
        result->cache_misses = e->cache_misses;
        result->find_var_calls = e->find_var_calls;
        result->read_bool_calls = e->read_bool_calls;
        result->cache_get_calls = e->cache_get_calls;
        result->cache_put_calls = e->cache_put_calls;
        result->write_calls = e->write_calls;
    }
}

#include "s18_plans.h"

typedef char S18CellSize[(sizeof(FeNode)<=32u)?1:-1];
typedef char S18StatementSize[(sizeof(FeParsedStmt)<=sizeof(((S18Plan*)0)->stmt))?1:-1];
static void s18_count(volatile uint32_t *p)
{
#ifdef __SWITCH__
    __atomic_add_fetch(p,1u,__ATOMIC_RELAXED);
#else
    ++*p; /* standalone tests have a single owner */
#endif
}

/* Cache successful syntax only. Exclude non-integer and long numeric
 * literals conservatively: parsing an exponent or a fraction may depend
 * on the caller's floating-point environment. The hash selects a slot,
 * it never establishes identity. No C string operation on guest bytes. */
static S18Plan *s18_lookup(S18Plans *plans,const char *src,size_t n)
{
    if(!n || n>S18_BYTES)return NULL;
    uint32_t h=2166136261u;
    unsigned digits=0;
    for(size_t i=0;i<n;i++){
        uint8_t c=(uint8_t)src[i];
        if(c=='.' || (digits && (c=='e' || c=='E')))return NULL;
        digits=(c>='0' && c<='9')?digits+1u:0;
        if(digits>15u)return NULL;
        h=(h^c)*16777619u;
    }
    return &plans->plan[(h^(h>>16))&(S18_SLOTS-1u)];
}

static int s18_parse(S18Plans *plans,FeParser *p,FeParsedStmt *stmt)
{
    if(!plans)return p_parse_statement(p,stmt);
    s18_count(&plans->tried);
    S18Plan *slot=s18_lookup(plans,p->src,p->len);
    if(slot && slot->len==p->len && slot->count<=S18_NODES &&
       !memcmp(p->src,slot->input,p->len)){
        s18_count(&plans->hit);
        if(!plans->verify){
            p->pos=p->len;
            p->node_count=slot->count;
            memcpy(stmt,slot->stmt,sizeof(*stmt));
            memcpy(p->nodes,slot->nodes,slot->count*sizeof(FeNode));
            return 1;
        }
        /* A fresh parse in verify controls all reads and writes. */
        int ok=p_parse_statement(p,stmt);
        s18_count(&plans->checked);
        if(!ok || p->node_count!=slot->count ||
           memcmp(slot->stmt,stmt,sizeof(*stmt)) ||
           memcmp(slot->nodes,p->nodes,slot->count*sizeof(FeNode))){
            s18_count(&plans->bad);
            slot->len=0;
        }
        return ok;
    }
    s18_count(&plans->miss);
    int ok=p_parse_statement(p,stmt);
    if(ok && slot && p->node_count<=S18_NODES){
        memcpy(slot->input,p->src,p->len);
        memcpy(slot->nodes,p->nodes,p->node_count*sizeof(FeNode));
        memcpy(slot->stmt,stmt,sizeof(*stmt));
        slot->count=p->node_count;
        slot->len=(uint32_t)p->len;
        s18_count(&plans->stored);
    }
    return ok;
}

#if defined(B04_AR44_AUDIT) || defined(AR44_UNIT)
#include "ar44_expr.inc"
#include "ar44_bank.inc"
#ifdef B04_AR44_CONSUME
#include "ar44_consume.inc"
#endif
#endif
static int fe_run(const T39FeHost *host, const char *src, size_t len,
                  T39FeResult *out, int commit, S18Plans *plans)
{
    FeParser parser;
    FeParsedStmt stmt;
    FeEval eval;
    T39FeResult result;
    T39FeValue value;
    size_t i;

    memset(&result, 0, sizeof(result));
    t39_fe_value_init(&result.value);
    result.status = T39_FE_ERR_ARGUMENT;

    if (host == NULL || src == NULL || len == 0u) {
        if (out != NULL)
            *out = result;
        return 0;
    }
    if (len > (size_t)T39_FE_INPUT_CAP) {
        result.status = T39_FE_ERR_LIMIT;
        result.error_pos = (size_t)T39_FE_INPUT_CAP;
        if (out != NULL)
            *out = result;
        return 0;
    }
    for (i = 0u; i < len; ++i) {
        if (src[i] == '\0') {
            result.status = T39_FE_ERR_SYNTAX;
            result.error_pos = i;
            if (out != NULL)
                *out = result;
            return 0;
        }
    }

    if(plans && !plans->verify){
        /* p_make_node initializes each used slot before publication. */
        parser.pos=0;parser.node_count=0;parser.depth=0;parser.error_pos=0;
        parser.call_name[0]='\0';
    }else memset(&parser, 0, sizeof(parser));
    parser.src = src;
    parser.len = len;
    parser.status = T39_FE_OK;
#if defined(B04_AR44_CONSUME) && (defined(B04_AR44_AUDIT) || defined(AR44_UNIT))
    /* Keep verify, cache and validate-only paths independent. Only parsing
     * changes. The evaluator obtains current values and commits once. */
    int planned = commit && !plans && ar44_consume(&parser,&stmt);
    if (planned) __atomic_fetch_add(&ar44_consumed,1,__ATOMIC_RELAXED);
    if (!planned && !s18_parse(plans,&parser,&stmt)) {
#else
    if (!s18_parse(plans,&parser,&stmt)) {
#endif
        result.status = parser.status;
        result.error_pos = parser.error_pos;
        fe_publish(&parser, NULL, &result);
        if (out != NULL)
            *out = result;
        return 0;
    }

    if(plans && !plans->verify){
        /* fe_cache_slot initializes a fresh entry. No previous statement's
         * variables or callback results are visible through cache_count. */
        memset((unsigned char*)&eval+offsetof(FeEval,cache_count),0,
               sizeof(eval)-offsetof(FeEval,cache_count));
    }else memset(&eval, 0, sizeof(eval));
#if defined(B04_AR44_AUDIT) || defined(AR44_UNIT)
#ifdef B04_AR44_CONSUME
    if (!planned)
#endif
        ar44_shadow(&parser,&stmt);
#endif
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

    if (!fe_plan_statement(&eval, &stmt, &value)) {
        result.status = eval.status == T39_FE_OK
                            ? T39_FE_ERR_VALUE : eval.status;
        result.error_pos = eval.error_pos;
        fe_publish(&parser, &eval, &result);
        if (out != NULL)
            *out = result;
        return 0;
    }
    if (commit && !fe_commit_pending(&eval)) {
        result.status = eval.status;
        result.error_pos = eval.error_pos;
        fe_publish(&parser, &eval, &result);
        if (out != NULL)
            *out = result;
        return 0;
    }

    result.status = T39_FE_OK;
    result.error_pos = 0u;
    fe_copy_value(&result.value, &value);
    fe_publish(&parser, &eval, &result);
    if (out != NULL)
        *out = result;
    return 1;
}

int s18_eval(S18Plans *plans,const T39FeHost *host,const char *src,size_t len,T39FeResult *out)
{
    return fe_run(host,src,len,out,1,plans);
}

int t39_fe_validate(const T39FeHost *host, const char *src, size_t len,
                    T39FeResult *out)
{
    return fe_run(host, src, len, out, 0, NULL);
}

int t39_fe_eval(const T39FeHost *host, const char *src, size_t len,
                T39FeResult *out)
{
    return fe_run(host, src, len, out, 1, NULL);
}

int t39_fe_eval_cstr(const T39FeHost *host, const char *src, T39FeResult *out)
{
    if (src == NULL)
        return fe_run(host, NULL, 0u, out, 1, NULL);
    return fe_run(host, src, strlen(src), out, 1, NULL);
}
