#include "t39_ar52_dispatch.h"

#include <string.h>

_Static_assert(T39_AR52_RECORD_USED_OFFSET + 4u <=
                   T39_AR52_RECORD_HASH_OFFSET,
               "record used/hash offsets");
_Static_assert(T39_AR52_RECORD_HASH_OFFSET + 4u <=
                   T39_AR52_RECORD_VALUE_OFFSET,
               "record hash/value offsets");
_Static_assert(T39_AR52_RECORD_NAME_OFFSET + T39_AR52_RECORD_NAME_CAP <=
                   T39_AR52_RECORD_STRING_OFFSET,
               "record path/string overlap");
_Static_assert(T39_AR52_RECORD_STRING_OFFSET + T39_AR52_RECORD_STRING_CAP ==
                   T39_AR52_RECORD_TAIL_OFFSET,
               "record string/tail layout");
_Static_assert(T39_AR52_RECORD_TAIL_OFFSET + T39_AR52_RECORD_TAIL_CAP <=
                   T39_AR52_RECORD_STRIDE,
               "record tail overflow");

const char *t39_ar52_status_name(T39Ar52Status status)
{
    switch (status) {
    case T39_AR52_OK: return "ok";
    case T39_AR52_DISABLED: return "disabled";
    case T39_AR52_ERR_ARGUMENT: return "argument";
    case T39_AR52_ERR_PRECONDITION: return "precondition";
    case T39_AR52_ERR_UNMAPPED: return "unmapped";
    case T39_AR52_ERR_READONLY: return "readonly";
    case T39_AR52_ERR_TABLE_UNINITIALIZED: return "table_uninitialized";
    case T39_AR52_ERR_TABLE_FULL: return "table_full";
    case T39_AR52_ERR_OVERFLOW: return "overflow";
    case T39_AR52_ERR_RECORD: return "record";
    case T39_AR52_ERR_UNSUPPORTED: return "unsupported";
    case T39_AR52_ERR_SYNTAX: return "syntax";
    case T39_AR52_ERR_LIMIT: return "limit";
    case T39_AR52_ERR_NO_HANDLER: return "no_handler";
    case T39_AR52_ERR_DECLINED: return "declined";
    case T39_AR52_ERR_NOT_MATCH: return "not_match";
    default: return "unknown";
    }
}

void t39_ar52_result_set(T39Ar52BuiltinResult *out, uint32_t eax_value,
                         int has_number, double number)
{
    if (out == NULL)
        return;
    out->eax = eax_value;
    out->has_number = has_number;
    out->number = number;
}

uint32_t t39_ar52_result_get_eax(const T39Ar52BuiltinResult *in)
{
    return in != NULL ? in->eax : 0u;
}

const char *t39_ar52_builtin_name(T39Ar52Builtin builtin)
{
    switch (builtin) {
    case T39_AR52_BUILTIN_NONE: return "none";
    case T39_AR52_BUILTIN_CONQUEST: return "Conquest";
    case T39_AR52_BUILTIN_ARRAY: return "Array";
    case T39_AR52_BUILTIN_ASSOC_ARRAY: return "AssocArray";
    default: return "unknown";
    }
}

int t39_ar52_text_is_bool(const char *text, size_t len, int *out_value)
{
    static const char t_true[4] = { 't', 'r', 'u', 'e' };
    static const char t_false[5] = { 'f', 'a', 'l', 's', 'e' };
    size_t i;

    if (text == NULL)
        return 0;
    if (len == 4u) {
        for (i = 0u; i < 4u; ++i) {
            unsigned char c = (unsigned char)text[i];
            if (c >= (unsigned char)'A' && c <= (unsigned char)'Z')
                c = (unsigned char)(c + 32u);
            if (c != (unsigned char)t_true[i])
                return 0;
        }
        if (out_value != NULL)
            *out_value = 1;
        return 1;
    }
    if (len == 5u) {
        for (i = 0u; i < 5u; ++i) {
            unsigned char c = (unsigned char)text[i];
            if (c >= (unsigned char)'A' && c <= (unsigned char)'Z')
                c = (unsigned char)(c + 32u);
            if (c != (unsigned char)t_false[i])
                return 0;
        }
        if (out_value != NULL)
            *out_value = 0;
        return 1;
    }
    return 0;
}

static int ar52_safe_path_char(unsigned char c)
{
    return (c >= (unsigned char)'A' && c <= (unsigned char)'Z') ||
           (c >= (unsigned char)'a' && c <= (unsigned char)'z') ||
           (c >= (unsigned char)'0' && c <= (unsigned char)'9') ||
           c == (unsigned char)'_' || c == (unsigned char)'-';
}

static int ar52_validate_canon_path(const char *path, size_t len)
{
    size_t i = 0u;
    int comp = 0;

    if (path == NULL || len == 0u || len > (size_t)T39_AR52_RECORD_NAME_MAX)
        return 0;
    if (path[0] != '#' && path[0] != '$')
        return 0;
    if (len == 1u)
        return 0;
    i = 1u;
    while (i < len) {
        unsigned char c = (unsigned char)path[i];
        if (c == (unsigned char)0)
            return 0;
        if (c == (unsigned char)'/') {
            if (comp == 0)
                return 0;
            comp = 0;
            ++i;
            continue;
        }
        if (c == (unsigned char)'[' || c == (unsigned char)']')
            return 0;
        if (c >= 0x81u) {
            unsigned char c2;
            if (i + 1u >= len)
                return 0;
            c2 = (unsigned char)path[i + 1u];
            if (c2 == 0u || c2 == (unsigned char)'/' ||
                c2 == (unsigned char)'[' || c2 == (unsigned char)']')
                return 0;
            i += 2u;
            comp = 1;
            continue;
        }
        if (!ar52_safe_path_char(c))
            return 0;
        ++i;
        comp = 1;
    }
    return comp != 0;
}

static int ar52_append_decimal(char *out, size_t cap, size_t *io,
                               uint32_t value)
{
    char digits[16];
    size_t nd = 0u;
    size_t o = *io;

    do {
        digits[nd++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    if (o + 1u + nd >= cap)
        return 0;
    out[o++] = '/';
    while (nd > 0u)
        out[o++] = digits[--nd];
    *io = o;
    return 1;
}

int t39_ar52_resolve_path_arg(const char *text, size_t len, char *out,
                              size_t cap, size_t *out_len,
                              T39Ar52PathResolveFn resolve, void *ctx)
{
    size_t i = 1u;
    size_t o = 1u;
    int comp = 0;

    if (text == NULL || out == NULL || cap == 0u || out_len == NULL ||
        len == 0u)
        return 0;
    if (text[0] != '#' && text[0] != '$')
        return 0;
    if (cap < 2u)
        return 0;
    out[0] = text[0];
    while (i < len) {
        unsigned char c = (unsigned char)text[i];
        if (c == 0u)
            return 0;
        if (c == (unsigned char)'/') {
            if (comp == 0 || o + 1u >= cap)
                return 0;
            out[o++] = '/';
            ++i;
            comp = 0;
            continue;
        }
        if (c == (unsigned char)'[') {
            char key[T39_AR52_RECORD_NAME_CAP];
            size_t klen = 0u;
            if (comp == 0)
                return 0;
            ++i;
            if (i >= len)
                return 0;
            if (text[i] == '"') {
                ++i;
                while (i < len && text[i] != '"') {
                    unsigned char ch = (unsigned char)text[i];
                    if (ch == 0u || ch == (unsigned char)'\\' ||
                        ch < 0x20u || ch == 0x7Fu ||
                        klen + 1u >= sizeof(key))
                        return 0;
                    if (ch >= 0x81u) {
                        if (i + 1u >= len || text[i + 1u] == 0)
                            return 0;
                        if (klen + 2u >= sizeof(key))
                            return 0;
                        key[klen++] = (char)ch;
                        key[klen++] = text[i + 1u];
                        i += 2u;
                    } else {
                        key[klen++] = (char)ch;
                        ++i;
                    }
                }
                if (i >= len || text[i] != '"' || klen == 0u)
                    return 0;
                ++i;
                if (i >= len || text[i] != ']')
                    return 0;
                ++i;
                if (resolve == NULL)
                    return 0;
                {
                    char resolved[T39_AR52_RECORD_NAME_CAP];
                    size_t rlen = 0u;
                    if (!resolve(ctx, out, o, key, klen, resolved,
                                 sizeof(resolved), &rlen))
                        return 0;
                    if (!ar52_validate_canon_path(resolved, rlen) ||
                        rlen <= o || resolved[0] != out[0] ||
                        memcmp(resolved, out, o) != 0 ||
                        resolved[o] != '/' || rlen >= cap)
                        return 0;
                    memcpy(out, resolved, rlen);
                    o = rlen;
                    comp = 1;
                }
                continue;
            }
            if (text[i] >= '0' && text[i] <= '9') {
                uint32_t value = 0u;
                while (i < len && text[i] >= '0' && text[i] <= '9') {
                    uint32_t d = (uint32_t)(text[i] - '0');
                    if (value > (0x7FFFFFFFu - d) / 10u)
                        return 0;
                    value = value * 10u + d;
                    ++i;
                }
                if (i >= len || text[i] != ']')
                    return 0;
                ++i;
                if (!ar52_append_decimal(out, cap, &o, value))
                    return 0;
                comp = 1;
                continue;
            }
            {
                unsigned char first = (unsigned char)text[i];
                if (!((first >= (unsigned char)'A' &&
                       first <= (unsigned char)'Z') ||
                      (first >= (unsigned char)'a' &&
                       first <= (unsigned char)'z') ||
                      first >= 0x81u))
                    return 0;
                while (i < len && text[i] != ']') {
                    unsigned char ch = (unsigned char)text[i];
                    if (ch == 0u || ch < 0x20u || ch == 0x7Fu ||
                        ch == (unsigned char)'[')
                        return 0;
                    if (ch >= 0x81u) {
                        if (i + 1u >= len || text[i + 1u] == 0)
                            return 0;
                        if (klen + 2u >= sizeof(key))
                            return 0;
                        key[klen++] = (char)ch;
                        key[klen++] = text[i + 1u];
                        i += 2u;
                        continue;
                    }
                    if (!ar52_safe_path_char(ch) ||
                        klen + 1u >= sizeof(key))
                        return 0;
                    key[klen++] = (char)ch;
                    ++i;
                }
                if (i >= len || text[i] != ']' || klen == 0u)
                    return 0;
                ++i;
                if (resolve == NULL)
                    return 0;
                {
                    char resolved[T39_AR52_RECORD_NAME_CAP];
                    size_t rlen = 0u;
                    if (!resolve(ctx, out, o, key, klen, resolved,
                                 sizeof(resolved), &rlen))
                        return 0;
                    if (!ar52_validate_canon_path(resolved, rlen) ||
                        rlen <= o || resolved[0] != out[0] ||
                        memcmp(resolved, out, o) != 0 ||
                        resolved[o] != '/' || rlen >= cap)
                        return 0;
                    memcpy(out, resolved, rlen);
                    o = rlen;
                    comp = 1;
                }
                continue;
            }
        }
        if (c >= 0x81u) {
            unsigned char c2;
            if (i + 1u >= len)
                return 0;
            c2 = (unsigned char)text[i + 1u];
            if (c2 == 0u || c2 == (unsigned char)'/' ||
                c2 == (unsigned char)'[' || c2 == (unsigned char)']')
                return 0;
            if (o + 2u >= cap)
                return 0;
            out[o++] = (char)c;
            out[o++] = (char)c2;
            i += 2u;
            comp = 1;
            continue;
        }
        if (!ar52_safe_path_char(c) || o + 1u >= cap)
            return 0;
        out[o++] = (char)c;
        ++i;
        comp = 1;
    }
    if (comp == 0 || o == 0u || o > (size_t)T39_AR52_RECORD_NAME_MAX)
        return 0;
    out[o] = '\0';
    if (!ar52_validate_canon_path(out, o))
        return 0;
    *out_len = o;
    return 1;
}

int t39_ar52_canon_path_arg(const char *text, size_t len, char *out,
                            size_t cap, size_t *out_len)
{
    return t39_ar52_resolve_path_arg(text, len, out, cap, out_len, NULL,
                                     NULL);
}

uint32_t t39_ar52_record_hash(const uint8_t *name, size_t name_len)
{
    uint32_t hash = 0u;
    size_t i;

    if (name == NULL)
        return 0u;
    for (i = 0u; i < name_len; ++i)
        hash += (uint32_t)name[i];
    return hash;
}

/* ---- Memory helpers ---- */

static int ar52_mem_ok(const T39Ar52Memory *mem)
{
    return mem != NULL &&
           mem->range_ok != NULL &&
           mem->range_writable != NULL &&
           mem->read8 != NULL &&
           mem->read32 != NULL &&
           mem->write8 != NULL &&
           mem->write32 != NULL;
}

static int ar52_range_ok(const T39Ar52Memory *mem, uint32_t va, uint32_t size)
{
    uint64_t end;

    if (mem == NULL || mem->range_ok == NULL)
        return 0;
    end = (uint64_t)va + (uint64_t)size;
    if (end > 0x100000000ULL)
        return 0;
    return mem->range_ok(mem->ctx, va, size) != 0;
}

static int ar52_range_writable(const T39Ar52Memory *mem, uint32_t va,
                               uint32_t size)
{
    uint64_t end;

    if (mem == NULL || mem->range_writable == NULL)
        return 0;
    end = (uint64_t)va + (uint64_t)size;
    if (end > 0x100000000ULL)
        return 0;
    return mem->range_writable(mem->ctx, va, size) != 0;
}

static int ar52_read8(const T39Ar52Memory *mem, uint32_t va, uint8_t *out)
{
    if (!ar52_range_ok(mem, va, 1u))
        return 0;
    *out = mem->read8(mem->ctx, va);
    return 1;
}

static int ar52_read32(const T39Ar52Memory *mem, uint32_t va, uint32_t *out)
{
    if (!ar52_range_ok(mem, va, 4u))
        return 0;
    *out = mem->read32(mem->ctx, va);
    return 1;
}

static int ar52_read_cstr(const T39Ar52Memory *mem, uint32_t va,
                          uint8_t *buf, uint32_t cap, uint32_t *out_len,
                          T39Ar52Status *status)
{
    uint32_t i;

    for (i = 0u; i < cap; ++i) {
        uint8_t c = 0u;
        if (!ar52_read8(mem, va + i, &c)) {
            *status = T39_AR52_ERR_UNMAPPED;
            return 0;
        }
        buf[i] = c;
        if (c == 0u) {
            *out_len = i;
            *status = T39_AR52_OK;
            return 1;
        }
    }
    *status = T39_AR52_ERR_RECORD;
    return 0;
}

static void ar52_write_double_le(const T39Ar52Memory *mem, uint32_t va,
                                 double value)
{
    uint64_t bits = 0u;
    uint32_t i;

    memcpy(&bits, &value, sizeof(bits));
    for (i = 0u; i < 8u; ++i) {
        uint8_t byte = (uint8_t)((bits >> (8u * i)) & 0xFFu);
        mem->write8(mem->ctx, va + i, byte);
    }
}

static void ar52_zero32(const T39Ar52Memory *mem, uint32_t va, uint32_t bytes)
{
    uint32_t i;

    for (i = 0u; i < bytes; i += 4u)
        mem->write32(mem->ctx, va + i, 0u);
}

/* ---- Exact #<basename>=TRUE record update (0x462B42 -> 0x438820) ---- */

static int ar52_set_flag_true_impl(const T39Ar52Config *cfg,
                                   const T39Ar52Memory *mem,
                                   const uint8_t *name, size_t name_len,
                                   T39Ar52FlagResult *out)
{
    uint32_t singleton = 0u;
    uint32_t table_base;
    uint32_t table_count;
    uint32_t hash;
    uint32_t i;
    int have_free = 0;
    int found = 0;
    uint32_t free_index = 0u;
    uint32_t found_index = 0u;
    uint32_t record_va = 0u;
    uint8_t previous_type = 0u;
    uint8_t string_updated = 0u;
    uint64_t span_end;
    size_t j;
    const char suffix[5] = { '=', 'T', 'R', 'U', 'E' };

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    out->status = T39_AR52_ERR_ARGUMENT;

    if (cfg == NULL || cfg->b04_t39_fast_eval == 0) {
        out->status = T39_AR52_DISABLED;
        return 0;
    }
    if (!ar52_mem_ok(mem) || name == NULL || name_len == 0u ||
        name_len > (size_t)T39_AR52_RECORD_NAME_MAX) {
        out->status = T39_AR52_ERR_ARGUMENT;
        return 0;
    }
    if (name[0] != (uint8_t)'#') {
        out->status = T39_AR52_ERR_PRECONDITION;
        return 0;
    }
    for (j = 0u; j < name_len; ++j) {
        uint8_t c = name[j];
        if (c == 0u) {
            out->status = T39_AR52_ERR_ARGUMENT;
            return 0;
        }
        /* 0x00462390/0x00462600 enter file-scan mutation paths on '/'/'['. */
        if (c == (uint8_t)'/' || c == (uint8_t)'[') {
            out->status = T39_AR52_ERR_PRECONDITION;
            return 0;
        }
    }
    if (name_len >= 8u && memcmp(name + 1u, "SYSTEM_", 7u) == 0) {
        /* 0x439101..0x43914F would call 0x0047CD70 worker_script_scene. */
        out->status = T39_AR52_ERR_PRECONDITION;
        return 0;
    }

    if (!ar52_read32(mem, (uint32_t)T39_AR52_SINGLETON_VA, &singleton)) {
        out->status = T39_AR52_ERR_UNMAPPED;
        return 0;
    }
    if (singleton == 0u) {
        /* 0x00463550 would allocate/initialize the singleton. */
        out->status = T39_AR52_ERR_TABLE_UNINITIALIZED;
        return 0;
    }
    table_base = singleton;
    table_count = (uint32_t)T39_AR52_HASH_COUNT;
    span_end = (uint64_t)table_base +
               (uint64_t)table_count * (uint64_t)T39_AR52_RECORD_STRIDE;
    if (span_end > 0x100000000ULL) {
        out->status = T39_AR52_ERR_OVERFLOW;
        return 0;
    }

    hash = t39_ar52_record_hash(name, name_len);

    for (i = 0u; i < table_count; ++i) {
        uint32_t candidate_va = table_base + i * (uint32_t)T39_AR52_RECORD_STRIDE;
        uint32_t used = 0u;
        uint32_t stored_hash = 0u;

        if (!ar52_read32(mem, candidate_va + (uint32_t)T39_AR52_RECORD_USED_OFFSET,
                         &used)) {
            out->status = T39_AR52_ERR_UNMAPPED;
            return 0;
        }
        if (!ar52_read32(mem, candidate_va + (uint32_t)T39_AR52_RECORD_HASH_OFFSET,
                         &stored_hash)) {
            out->status = T39_AR52_ERR_UNMAPPED;
            return 0;
        }
        if (stored_hash == hash) {
            uint8_t row_name[T39_AR52_RECORD_NAME_CAP];
            uint32_t row_len = 0u;
            T39Ar52Status rstatus = T39_AR52_OK;
            if (!ar52_read_cstr(mem,
                                candidate_va +
                                    (uint32_t)T39_AR52_RECORD_NAME_OFFSET,
                                row_name, (uint32_t)T39_AR52_RECORD_NAME_CAP,
                                &row_len, &rstatus)) {
                out->status = rstatus;
                return 0;
            }
            if ((size_t)row_len == name_len &&
                memcmp(row_name, name, name_len) == 0) {
                if (used == 0u) {
                    /* Stale hash/path match in an unused row: unproven. */
                    out->status = T39_AR52_ERR_RECORD;
                    return 0;
                }
                found = 1;
                found_index = i;
                break;
            }
        }
        if (used == 0u) {
            have_free = 1;
            free_index = i;
            break;
        }
    }

    if (found) {
        record_va = table_base + found_index * (uint32_t)T39_AR52_RECORD_STRIDE;
        if (!ar52_read8(mem, record_va, &previous_type)) {
            out->status = T39_AR52_ERR_UNMAPPED;
            return 0;
        }
        if (previous_type > 2u) {
            out->status = T39_AR52_ERR_RECORD;
            return 0;
        }
        if (!ar52_range_writable(mem, record_va,
                                 (uint32_t)T39_AR52_RECORD_NAME_OFFSET)) {
            out->status = T39_AR52_ERR_READONLY;
            return 0;
        }
        if (previous_type == 1u &&
            !ar52_range_writable(
                mem,
                record_va + (uint32_t)T39_AR52_RECORD_STRING_OFFSET,
                (uint32_t)T39_AR52_RECORD_STRING_CAP)) {
            out->status = T39_AR52_ERR_READONLY;
            return 0;
        }
    } else if (have_free) {
        record_va = table_base + free_index * (uint32_t)T39_AR52_RECORD_STRIDE;
        previous_type = 0u;
        if (!ar52_range_writable(mem, record_va,
                                 (uint32_t)T39_AR52_RECORD_STRIDE)) {
            out->status = T39_AR52_ERR_READONLY;
            return 0;
        }
    } else {
        out->status = T39_AR52_ERR_TABLE_FULL;
        return 0;
    }

    /* All preconditions and all required write ranges are validated. */
    if (!found) {
        ar52_zero32(mem, record_va, (uint32_t)T39_AR52_RECORD_STRIDE);
        mem->write32(mem->ctx,
                     record_va + (uint32_t)T39_AR52_RECORD_USED_OFFSET, 1u);
        mem->write32(mem->ctx,
                     record_va + (uint32_t)T39_AR52_RECORD_HASH_OFFSET, hash);
        for (j = 0u; j < name_len; ++j)
            mem->write8(mem->ctx,
                        record_va + (uint32_t)T39_AR52_RECORD_NAME_OFFSET +
                            (uint32_t)j,
                        name[j]);
        mem->write8(mem->ctx,
                    record_va + (uint32_t)T39_AR52_RECORD_NAME_OFFSET +
                        (uint32_t)name_len,
                    0u);
    } else if (previous_type == 1u) {
        /* 0x4390B1..0x4390D9: zero 0x400 string bytes then copy "TRUE". */
        ar52_zero32(mem,
                    record_va + (uint32_t)T39_AR52_RECORD_STRING_OFFSET,
                    (uint32_t)T39_AR52_RECORD_STRING_CAP);
        mem->write8(mem->ctx,
                    record_va + (uint32_t)T39_AR52_RECORD_STRING_OFFSET + 0u,
                    (uint8_t)'T');
        mem->write8(mem->ctx,
                    record_va + (uint32_t)T39_AR52_RECORD_STRING_OFFSET + 1u,
                    (uint8_t)'R');
        mem->write8(mem->ctx,
                    record_va + (uint32_t)T39_AR52_RECORD_STRING_OFFSET + 2u,
                    (uint8_t)'U');
        mem->write8(mem->ctx,
                    record_va + (uint32_t)T39_AR52_RECORD_STRING_OFFSET + 3u,
                    (uint8_t)'E');
        string_updated = 1u;
    }

    /* Exact finalization: type=2 and double 1.0 (0x438EED / 0x4390F7). */
    mem->write8(mem->ctx, record_va, 2u);
    ar52_write_double_le(mem,
                         record_va + (uint32_t)T39_AR52_RECORD_VALUE_OFFSET,
                         1.0);

    out->status = T39_AR52_OK;
    out->record_va = record_va;
    out->record_index = found ? found_index : free_index;
    out->hash = hash;
    out->name_len = (uint32_t)name_len;
    out->previous_type = previous_type;
    out->final_type = 2u;
    out->created = found ? 0u : 1u;
    out->string_updated = string_updated;
    for (j = 0u; j < name_len; ++j)
        out->name[j] = (char)name[j];
    out->name[name_len] = '\0';

    {
        size_t slen = 0u;
        for (j = 0u; j < name_len; ++j)
            out->source_text[slen++] = (char)name[j];
        for (j = 0u; j < sizeof(suffix); ++j)
            out->source_text[slen++] = suffix[j];
        out->source_text[slen] = '\0';
        out->source_len = (uint32_t)slen;
    }
    return 1;
}

/* Lowercase "ev"/"bg" prefix plus safe identifier bytes for the exact
 * constructed source.  Bytes >= 0x81 are accepted as two-byte pairs, like
 * the script tokenizer's multibyte identifier handling; ASCII specials that
 * could change 0x438D10 parsing are rejected fail-closed. */
static int ar52_safe_basename(const uint8_t *p, uint32_t len,
                              int require_ev_bg)
{
    uint32_t i = 0u;

    if (len < 2u)
        return 0;
    if (require_ev_bg) {
        if (!((p[0] == (uint8_t)'e' && p[1] == (uint8_t)'v') ||
              (p[0] == (uint8_t)'b' && p[1] == (uint8_t)'g')))
            return 0;
    }
    while (i < len) {
        uint8_t c = p[i];
        if (c >= 0x81u) {
            if (i + 1u >= len)
                return 0;
            if (p[i + 1u] == 0u)
                return 0;
            i += 2u;
            continue;
        }
        if ((c >= (uint8_t)'A' && c <= (uint8_t)'Z') ||
            (c >= (uint8_t)'a' && c <= (uint8_t)'z') ||
            (c >= (uint8_t)'0' && c <= (uint8_t)'9') ||
            c == (uint8_t)'_' || c == (uint8_t)'-') {
            ++i;
            continue;
        }
        return 0;
    }
    return 1;
}

int t39_ar52_set_flag_true(const T39Ar52Config *cfg, const T39Ar52Memory *mem,
                           const uint8_t *name, size_t name_len,
                           T39Ar52FlagResult *out)
{
    return ar52_set_flag_true_impl(cfg, mem, name, name_len, out);
}

int t39_ar52_eval_462b42(const T39Ar52Config *cfg, const T39Ar52Memory *mem,
                         uint32_t ctx_va, uint32_t out_va,
                         const uint8_t *src, size_t src_len,
                         T39Ar52FlagResult *out)
{
    uint8_t name[T39_AR52_RECORD_NAME_CAP];
    size_t basename_len;
    size_t i;

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    out->status = T39_AR52_ERR_ARGUMENT;

    if (cfg == NULL || cfg->b04_t39_fast_eval == 0) {
        out->status = T39_AR52_DISABLED;
        return 0;
    }
    if (ctx_va != 0u || out_va != 0u) {
        out->status = T39_AR52_ERR_PRECONDITION;
        return 0;
    }
    if (src == NULL || src_len == 0u ||
        src_len > (size_t)(T39_AR52_RECORD_NAME_MAX + 6u)) {
        out->status = (src != NULL && src_len > 0u)
                          ? T39_AR52_ERR_PRECONDITION
                          : T39_AR52_ERR_ARGUMENT;
        return 0;
    }
    if (memchr(src, 0, src_len) != NULL) {
        out->status = T39_AR52_ERR_ARGUMENT;
        return 0;
    }
    if (src_len < 8u || src[0] != (uint8_t)'#' ||
        memcmp(src + src_len - 5u, "=TRUE", 5u) != 0) {
        out->status = T39_AR52_ERR_PRECONDITION;
        return 0;
    }
    basename_len = src_len - 6u;
    if (basename_len < 2u || basename_len > 126u ||
        !ar52_safe_basename(src + 1u, (uint32_t)basename_len, 1)) {
        out->status = T39_AR52_ERR_PRECONDITION;
        return 0;
    }
    name[0] = (uint8_t)'#';
    for (i = 0u; i < basename_len; ++i)
        name[1u + i] = src[1u + i];
    return ar52_set_flag_true_impl(cfg, mem, name, basename_len + 1u, out);
}

int t39_ar52_texture_flag_true_from_path(const T39Ar52Config *cfg,
                                         const T39Ar52Memory *mem,
                                         const uint8_t *path, size_t path_len,
                                         T39Ar52FlagResult *out)
{
    uint8_t name[T39_AR52_RECORD_NAME_CAP];
    uint32_t len;
    uint32_t trimmed_end;
    uint32_t base = 0u;
    uint32_t basename_len;
    int ext_matched = 0;
    int has_slash = 0;
    uint32_t i;
    uint32_t j;

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    out->status = T39_AR52_ERR_ARGUMENT;

    if (cfg == NULL || cfg->b04_t39_fast_eval == 0) {
        out->status = T39_AR52_DISABLED;
        return 0;
    }
    if (path == NULL || path_len == 0u) {
        out->status = T39_AR52_ERR_ARGUMENT;
        return 0;
    }
    if (memchr(path, 0, path_len) != NULL) {
        out->status = T39_AR52_ERR_ARGUMENT;
        return 0;
    }
    if (path_len > (size_t)T39_AR52_PATH_CAP) {
        out->status = T39_AR52_ERR_LIMIT;
        return 0;
    }
    len = (uint32_t)path_len;
    if (len <= 5u) {
        out->status = T39_AR52_ERR_PRECONDITION;
        return 0;
    }

    /* Exact 0x4629FA..0x462A64 three-letter extension trim. */
    if (path[len - 4u] == (uint8_t)'.') {
        uint8_t c1 = path[len - 3u];
        uint8_t c2 = path[len - 2u];
        uint8_t c3 = path[len - 1u];
        int jpg = ((c1 == (uint8_t)'J' || c1 == (uint8_t)'j') &&
                   (c2 == (uint8_t)'P' || c2 == (uint8_t)'p') &&
                   (c3 == (uint8_t)'G' || c3 == (uint8_t)'g'));
        int png = ((c1 == (uint8_t)'P' || c1 == (uint8_t)'p') &&
                   (c2 == (uint8_t)'N' || c2 == (uint8_t)'n') &&
                   (c3 == (uint8_t)'G' || c3 == (uint8_t)'g'));
        int bmp = ((c1 == (uint8_t)'B' || c1 == (uint8_t)'b') &&
                   (c2 == (uint8_t)'M' || c2 == (uint8_t)'m') &&
                   (c3 == (uint8_t)'P' || c3 == (uint8_t)'p'));
        if (jpg || png || bmp) {
            ext_matched = 1;
            trimmed_end = len - 4u;
        } else {
            trimmed_end = len - 1u;
        }
    } else {
        trimmed_end = len - 1u;
    }
    (void)ext_matched;

    for (i = 0u; i < len; ++i) {
        if (path[i] == (uint8_t)'/') {
            has_slash = 1;
            break;
        }
    }
    if (has_slash) {
        uint32_t idx = trimmed_end;
        while (idx > 0u && path[idx] != (uint8_t)'/')
            --idx;
        if (path[idx] == (uint8_t)'/')
            base = idx + 1u;
        else
            base = 0u;
    }
    if (trimmed_end < base) {
        out->status = T39_AR52_ERR_PRECONDITION;
        return 0;
    }
    basename_len = trimmed_end - base;
    if (basename_len < 2u || basename_len > 126u ||
        !ar52_safe_basename(path + base, basename_len, 1)) {
        out->status = T39_AR52_ERR_PRECONDITION;
        return 0;
    }
    name[0] = (uint8_t)'#';
    for (j = 0u; j < basename_len; ++j)
        name[1u + j] = path[base + j];
    return ar52_set_flag_true_impl(cfg, mem, name, (size_t)basename_len + 1u,
                                   out);
}

/* ---- Engine-interface dispatch ---- */

static int ar52_is_ws(unsigned char c)
{
    return c == (unsigned char)' ' || c == (unsigned char)'\t' ||
           c == (unsigned char)'\r' || c == (unsigned char)'\n';
}

static int ar52_detect_builtin(const char *src, size_t len,
                               T39Ar52Builtin *out_builtin,
                               size_t *out_name_len, size_t *out_open)
{
    if (len >= 9u && memcmp(src, "Conquest(", 9u) == 0) {
        *out_builtin = T39_AR52_BUILTIN_CONQUEST;
        *out_name_len = 8u;
        *out_open = 8u;
        return 1;
    }
    if (len >= 6u && memcmp(src, "Array(", 6u) == 0) {
        *out_builtin = T39_AR52_BUILTIN_ARRAY;
        *out_name_len = 5u;
        *out_open = 5u;
        return 1;
    }
    if (len >= 11u && memcmp(src, "AssocArray(", 11u) == 0) {
        *out_builtin = T39_AR52_BUILTIN_ASSOC_ARRAY;
        *out_name_len = 10u;
        *out_open = 10u;
        return 1;
    }
    return 0;
}

static T39Ar52Status ar52_append_arg(const char *src, size_t start, size_t end,
                                     T39Ar52Arg *args, uint32_t *argc)
{
    size_t s = start;
    size_t e = end;

    while (s < e && ar52_is_ws((unsigned char)src[s]))
        ++s;
    while (e > s && ar52_is_ws((unsigned char)src[e - 1u]))
        --e;
    if (e <= s)
        return T39_AR52_ERR_SYNTAX;
    if (e - s > (size_t)T39_AR52_ARG_SLICE_CAP)
        return T39_AR52_ERR_LIMIT;
    if (*argc >= (uint32_t)T39_AR52_MAX_ARGS)
        return T39_AR52_ERR_LIMIT;
    args[*argc].text = src + s;
    args[*argc].len = e - s;
    args[*argc].offset = s;
    *argc += 1u;
    return T39_AR52_OK;
}

static T39Ar52Status ar52_parse_call(const char *src, size_t len,
                                     T39Ar52Call *call, T39Ar52Arg *args)
{
    T39Ar52Builtin builtin = T39_AR52_BUILTIN_NONE;
    size_t name_len = 0u;
    size_t open_pos = 0u;
    size_t i;
    size_t arg_start;
    uint32_t argc = 0u;
    uint32_t bracket_depth = 0u;
    int in_string = 0;
    int escape = 0;
    int closed = 0;
    T39Ar52Status st = T39_AR52_OK;

    memset(call, 0, sizeof(*call));
    if (!ar52_detect_builtin(src, len, &builtin, &name_len, &open_pos))
        return T39_AR52_ERR_NOT_MATCH;

    arg_start = open_pos + 1u;
    for (i = open_pos + 1u; i < len; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (in_string) {
            if (escape) {
                escape = 0;
            } else if (c == (unsigned char)'\\') {
                escape = 1;
            } else if (c == (unsigned char)'"') {
                in_string = 0;
            }
            continue;
        }
        if (c == (unsigned char)'"') {
            in_string = 1;
            escape = 0;
            continue;
        }
        if (c == (unsigned char)'[') {
            if (bracket_depth >= 4u)
                return T39_AR52_ERR_LIMIT;
            ++bracket_depth;
            continue;
        }
        if (c == (unsigned char)']') {
            if (bracket_depth == 0u)
                return T39_AR52_ERR_SYNTAX;
            --bracket_depth;
            continue;
        }
        if (bracket_depth > 0u) {
            if (c == (unsigned char)'(' || c == (unsigned char)')')
                return T39_AR52_ERR_UNSUPPORTED;
            continue;
        }
        if (c == (unsigned char)'(')
            return T39_AR52_ERR_UNSUPPORTED; /* nested call/paren */
        if (c == (unsigned char)')') {
            closed = 1;
            break;
        }
        if (c == (unsigned char)',') {
            st = ar52_append_arg(src, arg_start, i, args, &argc);
            if (st != T39_AR52_OK)
                return st;
            arg_start = i + 1u;
        }
    }
    if (!closed || in_string || escape || bracket_depth != 0u)
        return T39_AR52_ERR_SYNTAX;
    if (i + 1u != len)
        return T39_AR52_ERR_SYNTAX;
    st = ar52_append_arg(src, arg_start, i, args, &argc);
    if (st != T39_AR52_OK)
        return st;

    call->builtin = builtin;
    call->name = src;
    call->name_len = name_len;
    call->source = src;
    call->source_len = len;
    call->args = args;
    call->argc = argc;
    return T39_AR52_OK;
}

static int ar52_dispatch_expected(const T39Ar52Config *cfg,
                                  const T39Ar52EngineOps *ops,
                                  T39Ar52Builtin expected,
                                  const char *src, size_t src_len,
                                  T39Ar52BuiltinResult *out,
                                  T39Ar52DispatchStats *stats)
{
    size_t start = 0u;
    size_t end = 0u;
    const char *trimmed;
    size_t trimmed_len;
    T39Ar52Arg args[T39_AR52_MAX_ARGS];
    T39Ar52Call call;
    T39Ar52Status st;
    T39Ar52BuiltinHandler handler = NULL;
    T39Ar52BuiltinResult cb_out;
    int cb_rc;
    size_t i;

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    out->status = T39_AR52_ERR_ARGUMENT;
    out->builtin = T39_AR52_BUILTIN_NONE;

    if (cfg == NULL || cfg->b04_t39_fast_eval == 0) {
        out->status = T39_AR52_DISABLED;
        return 0;
    }
    if (stats != NULL)
        stats->attempted += 1u;

    if (ops == NULL) {
        out->status = T39_AR52_ERR_ARGUMENT;
        if (stats != NULL)
            stats->declined += 1u;
        return 0;
    }
    if (src == NULL || src_len == 0u) {
        out->status = T39_AR52_ERR_ARGUMENT;
        if (stats != NULL)
            stats->declined += 1u;
        return 0;
    }
    if (src_len > (size_t)T39_AR52_CALL_INPUT_CAP) {
        out->status = T39_AR52_ERR_LIMIT;
        if (stats != NULL)
            stats->declined += 1u;
        return 0;
    }
    for (i = 0u; i < src_len; ++i) {
        if (src[i] == '\0') {
            out->status = T39_AR52_ERR_SYNTAX;
            if (stats != NULL)
                stats->declined += 1u;
            return 0;
        }
    }
    while (start < src_len && ar52_is_ws((unsigned char)src[start]))
        ++start;
    end = src_len;
    while (end > start && ar52_is_ws((unsigned char)src[end - 1u]))
        --end;
    if (end <= start) {
        out->status = T39_AR52_ERR_SYNTAX;
        if (stats != NULL)
            stats->declined += 1u;
        return 0;
    }
    trimmed = src + start;
    trimmed_len = end - start;

    st = ar52_parse_call(trimmed, trimmed_len, &call, args);
    if (st != T39_AR52_OK) {
        out->status = st;
        if (stats != NULL)
            stats->declined += 1u;
        return 0;
    }
    if (expected != T39_AR52_BUILTIN_NONE && call.builtin != expected) {
        out->status = T39_AR52_ERR_NOT_MATCH;
        if (stats != NULL)
            stats->declined += 1u;
        return 0;
    }
    if (stats != NULL && (uint32_t)call.builtin <
                              (uint32_t)T39_AR52_BUILTIN_COUNT)
        stats->per_builtin_attempted[(uint32_t)call.builtin] += 1u;

    switch (call.builtin) {
    case T39_AR52_BUILTIN_CONQUEST:
        handler = ops->conquest;
        break;
    case T39_AR52_BUILTIN_ARRAY:
        handler = ops->array;
        break;
    case T39_AR52_BUILTIN_ASSOC_ARRAY:
        handler = ops->assoc_array;
        break;
    default:
        handler = NULL;
        break;
    }
    if (handler == NULL) {
        out->status = T39_AR52_ERR_NO_HANDLER;
        out->builtin = call.builtin;
        out->argc = call.argc;
        if (stats != NULL)
            stats->declined += 1u;
        return 0;
    }

    memset(&cb_out, 0, sizeof(cb_out));
    cb_out.status = T39_AR52_OK;
    cb_out.builtin = call.builtin;
    cb_out.argc = call.argc;
    cb_rc = handler(ops->ctx, &call, &cb_out);
    if (cb_rc == 0) {
        out->status = T39_AR52_ERR_DECLINED;
        out->builtin = call.builtin;
        out->argc = call.argc;
        if (stats != NULL)
            stats->declined += 1u;
        return 0;
    }

    *out = cb_out;
    out->status = T39_AR52_OK;
    out->builtin = call.builtin;
    out->argc = call.argc;
    if (stats != NULL) {
        stats->handled += 1u;
        if ((uint32_t)call.builtin < (uint32_t)T39_AR52_BUILTIN_COUNT)
            stats->per_builtin_handled[(uint32_t)call.builtin] += 1u;
    }
    return 1;
}

int t39_ar52_dispatch_engine_call(const T39Ar52Config *cfg,
                                  const T39Ar52EngineOps *ops,
                                  const char *src, size_t src_len,
                                  T39Ar52BuiltinResult *out,
                                  T39Ar52DispatchStats *stats)
{
    return ar52_dispatch_expected(cfg, ops, T39_AR52_BUILTIN_NONE, src, src_len,
                                  out, stats);
}

int t39_ar52_dispatch_conquest(const T39Ar52Config *cfg,
                               const T39Ar52EngineOps *ops,
                               const char *src, size_t src_len,
                               T39Ar52BuiltinResult *out)
{
    return ar52_dispatch_expected(cfg, ops, T39_AR52_BUILTIN_CONQUEST, src,
                                  src_len, out, NULL);
}

int t39_ar52_dispatch_array(const T39Ar52Config *cfg,
                            const T39Ar52EngineOps *ops,
                            const char *src, size_t src_len,
                            T39Ar52BuiltinResult *out)
{
    return ar52_dispatch_expected(cfg, ops, T39_AR52_BUILTIN_ARRAY, src,
                                  src_len, out, NULL);
}

int t39_ar52_dispatch_assoc_array(const T39Ar52Config *cfg,
                                  const T39Ar52EngineOps *ops,
                                  const char *src, size_t src_len,
                                  T39Ar52BuiltinResult *out)
{
    return ar52_dispatch_expected(cfg, ops, T39_AR52_BUILTIN_ASSOC_ARRAY, src,
                                  src_len, out, NULL);
}
