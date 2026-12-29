#include "t39_native_lookup.h"

/*
 * Lift cross-reference map (generated/startup_lifted.c):
 *
 *   34939-34945 / loc_00462600  b04_script_path entry, frame 0x88 leaf.
 *   34957-34969                 stack locals; '/' + NUL at frame[0..1].
 *   34972-34980                 query NULL or first byte 0 -> return 0.
 *   34980-35014 / 00462625..48  first byte '#' -> 0x2000 records, singleton;
 *                               '$' -> 0x2800 records, singleton + 0xA30000;
 *                               anything else -> loc_0046271A return 0.
 *   35015-35033 / 0046264D..70  memset 0x80-byte buffer, strlen/copy query.
 *   35055-35065 / 00462687..93  b04_save_file_scan(buffer, 0): side-effecting
 *                               '[' branch -> decline unsupported.
 *   35062-35075 / 00462693..A2  _mbsstr(buffer, "/"): slash ->
 *                               b04_save_record_full mutation -> decline.
 *   35098-35107 / 004626BF..C6  b04_path_tail_helper(buffer) byte-sum hash.
 *   35104-35175 / 004626C6..F6  i = 0 .. count-1; stride 0x518; compare
 *                               MEM32(record+8) to hash, then path_compare
 *                               with record+0x18; hit returns record base.
 *   35154 / loc_004626F6        miss return eax=0.
 *   35180 / loc_0046271A        bad prefix return 0.
 *   35192 / loc_00462725        null/empty return 0.
 *   35222-35476 / 00414840..   b04_path_compare: equality of non-empty
 *                               NUL-terminated strings (returns 1 or 0).
 *   32616-32662 / 00414A20..   b04_path_tail_helper: uint32 byte sum until
 *                               NUL (0 for NULL/empty).
 */

static void nl_result_reset(T39NlResult *result)
{
    if (result == NULL)
        return;
    result->status = T39_NL_OK;
    result->found = 0;
    result->record_va = 0u;
    result->record_index = 0u;
    result->hash = 0u;
    result->entries_scanned = 0u;
    result->hash_matches = 0u;
}

static int nl_mem_ok(const T39NlMemory *mem)
{
    return mem != NULL &&
           mem->range_ok != NULL &&
           mem->read8 != NULL &&
           mem->read32 != NULL;
}

/* Return nonzero only when the whole [va, va + size) range fits in 32 bits
 * and the guest-memory callback accepts it. */
static int nl_range_ok(const T39NlMemory *mem, uint32_t va, uint32_t size)
{
    uint64_t end;

    if (mem == NULL || mem->range_ok == NULL)
        return 0;
    end = (uint64_t)va + (uint64_t)size;
    if (end > 0x100000000ULL)
        return 0;
    return mem->range_ok(mem->ctx, va, size) != 0;
}

static T39NlStatus nl_read8(const T39NlMemory *mem, uint32_t va,
                            uint8_t *out_value)
{
    if (!nl_range_ok(mem, va, 1u))
        return T39_NL_ERR_UNMAPPED;
    *out_value = mem->read8(mem->ctx, va);
    return T39_NL_OK;
}

static T39NlStatus nl_read32(const T39NlMemory *mem, uint32_t va,
                             uint32_t *out_value)
{
    if (!nl_range_ok(mem, va, 4u))
        return T39_NL_ERR_UNMAPPED;
    *out_value = mem->read32(mem->ctx, va);
    return T39_NL_OK;
}

/*
 * Bounded equivalent of the unbounded strlen+copy into the lifted 0x80-byte
 * frame slot.  Scans at most T39_NL_PATH_CAP bytes; seeing no NUL by then is
 * a fail-closed PATH_LIMIT (the original would copy 0x80+ bytes and overflow
 * its frame).  On success buf[0..len-1] are the bytes before NUL and buf[len]
 * is NUL when len < T39_NL_PATH_CAP.
 */
static T39NlStatus nl_read_cstr(const T39NlMemory *mem, uint32_t va,
                                uint8_t *buf, uint32_t *out_len)
{
    uint32_t i;

    for (i = 0u; i < (uint32_t)T39_NL_PATH_CAP; ++i) {
        uint64_t at = (uint64_t)va + (uint64_t)i;
        uint8_t c = 0u;
        T39NlStatus status;

        if (at > 0xFFFFFFFFULL)
            return T39_NL_ERR_UNMAPPED;
        status = nl_read8(mem, (uint32_t)at, &c);
        if (status != T39_NL_OK)
            return status;
        if (c == 0u) {
            buf[i] = 0u;
            *out_len = i;
            return T39_NL_OK;
        }
        buf[i] = c;
    }
    *out_len = (uint32_t)T39_NL_PATH_CAP;
    return T39_NL_ERR_PATH_LIMIT;
}

const char *t39_nl_status_name(T39NlStatus status)
{
    switch (status) {
    case T39_NL_OK:
        return "ok";
    case T39_NL_ERR_ARGUMENT:
        return "argument";
    case T39_NL_ERR_UNMAPPED:
        return "unmapped";
    case T39_NL_ERR_OVERFLOW:
        return "overflow";
    case T39_NL_ERR_PATH_LIMIT:
        return "path_limit";
    case T39_NL_ERR_CHAIN_LIMIT:
        return "chain_limit";
    case T39_NL_ERR_UNSUPPORTED:
        return "unsupported";
    default:
        return "unknown";
    }
}

T39NlStatus t39_nl_path_hash_va(const T39NlMemory *mem, uint32_t path_va,
                                uint32_t *out_hash)
{
    uint8_t path[T39_NL_PATH_CAP];
    uint32_t len = 0u;
    uint32_t hash = 0u;
    uint32_t i;
    T39NlStatus status;

    if (out_hash == NULL)
        return T39_NL_ERR_ARGUMENT;
    *out_hash = 0u;
    if (!nl_mem_ok(mem))
        return T39_NL_ERR_ARGUMENT;
    if (path_va == 0u)
        return T39_NL_ERR_UNMAPPED;

    status = nl_read_cstr(mem, path_va, path, &len);
    if (status != T39_NL_OK)
        return status;

    /* 0x00414A20: eax += zero-extended byte; loop ends at NUL. */
    for (i = 0u; i < len; ++i)
        hash += (uint32_t)path[i];
    *out_hash = hash;
    return T39_NL_OK;
}

T39NlStatus t39_nl_path_compare_va(const T39NlMemory *mem, uint32_t a_va,
                                   uint32_t b_va, int *out_equal)
{
    uint8_t a[T39_NL_PATH_CAP];
    uint8_t b[T39_NL_PATH_CAP];
    uint32_t a_len = 0u;
    uint32_t b_len = 0u;
    uint32_t i;
    T39NlStatus status;

    if (out_equal == NULL)
        return T39_NL_ERR_ARGUMENT;
    *out_equal = 0;
    if (!nl_mem_ok(mem))
        return T39_NL_ERR_ARGUMENT;
    if (a_va == 0u || b_va == 0u)
        return T39_NL_ERR_UNMAPPED;

    status = nl_read_cstr(mem, a_va, a, &a_len);
    if (status != T39_NL_OK)
        return status;
    status = nl_read_cstr(mem, b_va, b, &b_len);
    if (status != T39_NL_OK)
        return status;

    /* 0x00414840 rejects NULL and empty strings before comparing. */
    if (a_len == 0u || b_len == 0u)
        return T39_NL_OK;
    if (a_len != b_len)
        return T39_NL_OK;
    for (i = 0u; i < a_len; ++i) {
        if (a[i] != b[i])
            return T39_NL_OK;
    }
    *out_equal = 1;
    return T39_NL_OK;
}

int t39_nl_lookup_table(const T39NlMemory *mem, uint32_t table_base,
                        uint32_t count, const uint8_t *path,
                        uint32_t path_len, const T39NlConfig *config,
                        T39NlResult *out)
{
    T39NlResult local;
    T39NlResult *result = (out != NULL) ? out : &local;
    uint32_t hash = 0u;
    uint32_t limit = (uint32_t)T39_NL_MAX_CHAIN;
    uint32_t i;
    uint64_t span_end;

    nl_result_reset(result);
    if (!nl_mem_ok(mem) || path == NULL || path_len == 0u) {
        result->status = T39_NL_ERR_ARGUMENT;
        return 0;
    }
    if (path_len >= (uint32_t)T39_NL_PATH_CAP) {
        result->status = T39_NL_ERR_PATH_LIMIT;
        return 0;
    }
    for (i = 0u; i < path_len; ++i) {
        if (path[i] == 0u) {
            result->status = T39_NL_ERR_ARGUMENT;
            return 0;
        }
    }
    if (config != NULL && config->max_chain != 0u) {
        if (config->max_chain > (uint32_t)T39_NL_MAX_CHAIN) {
            result->status = T39_NL_ERR_CHAIN_LIMIT;
            return 0;
        }
        limit = config->max_chain;
    }
    if (count > limit) {
        result->status = T39_NL_ERR_CHAIN_LIMIT;
        return 0;
    }
    if (table_base == 0u) {
        result->status = T39_NL_ERR_UNMAPPED;
        return 0;
    }

    /* 32-bit guest address arithmetic must not wrap past the address space. */
    span_end = (uint64_t)table_base +
               (uint64_t)count * (uint64_t)T39_NL_RECORD_STRIDE;
    if (span_end > 0x100000000ULL) {
        result->status = T39_NL_ERR_OVERFLOW;
        return 0;
    }

    /* 0x004626BF -> 0x00414A20: uint32 sum of path bytes. */
    for (i = 0u; i < path_len; ++i)
        hash += (uint32_t)path[i];
    result->hash = hash;

    /* 0x004626C6..0x004626F6: fixed-stride scan, no early hole stop. */
    for (i = 0u; i < count; ++i) {
        uint64_t record64 = (uint64_t)table_base +
                            (uint64_t)i * (uint64_t)T39_NL_RECORD_STRIDE;
        uint32_t record_va = (uint32_t)record64;
        uint32_t stored_hash = 0u;
        T39NlStatus status;

        status = nl_read32(mem,
                           record_va + (uint32_t)T39_NL_RECORD_HASH_OFFSET,
                           &stored_hash);
        if (status != T39_NL_OK) {
            result->status = status;
            return 0;
        }
        result->entries_scanned += 1u;

        if (stored_hash != hash)
            continue;
        result->hash_matches += 1u;

        {
            uint8_t record_path[T39_NL_PATH_CAP];
            uint32_t record_len = 0u;
            uint32_t j;

            status = nl_read_cstr(
                mem,
                record_va + (uint32_t)T39_NL_RECORD_PATH_OFFSET,
                record_path, &record_len);
            if (status != T39_NL_OK) {
                result->status = status;
                return 0;
            }
            if (record_len == 0u || record_len != path_len)
                continue;
            for (j = 0u; j < record_len; ++j) {
                if (record_path[j] != path[j])
                    break;
            }
            if (j == record_len) {
                result->status = T39_NL_OK;
                result->found = 1;
                result->record_va = record_va;
                result->record_index = i;
                return 1;
            }
        }
    }

    result->status = T39_NL_OK;
    result->found = 0;
    return 0;
}

uint32_t t39_nl_script_path_462600(const T39NlMemory *mem, uint32_t query_va,
                                   const T39NlConfig *config,
                                   T39NlResult *out)
{
    T39NlResult local;
    T39NlResult *result = (out != NULL) ? out : &local;
    uint8_t first = 0u;
    uint8_t path[T39_NL_PATH_CAP];
    uint32_t path_len = 0u;
    uint32_t count = 0u;
    uint32_t offset = 0u;
    uint32_t singleton = 0u;
    uint32_t table_base;
    uint32_t i;
    uint64_t base64;
    T39NlStatus status;

    nl_result_reset(result);
    if (!nl_mem_ok(mem)) {
        result->status = T39_NL_ERR_ARGUMENT;
        return 0u;
    }
    if (query_va == 0u) {
        result->status = T39_NL_ERR_UNMAPPED;
        return 0u;
    }

    status = nl_read8(mem, query_va, &first);
    if (status != T39_NL_OK) {
        result->status = status;
        return 0u;
    }
    if (first == 0u) {
        result->status = T39_NL_OK;
        return 0u;
    }

    /* 0x00462625..0x00462648: prefix selects table count and '$' offset. */
    if (first == 0x23u) {                 /* '#' */
        count = (uint32_t)T39_NL_HASH_COUNT;
        offset = 0u;
    } else if (first == 0x24u) {          /* '$' */
        count = (uint32_t)T39_NL_DOLLAR_COUNT;
        offset = (uint32_t)T39_NL_DOLLAR_TABLE_OFFSET;
    } else {
        result->status = T39_NL_OK;
        return 0u;                        /* 0x0046271A */
    }

    /* 0x00463550 returns the singleton pointer stored at 0x005DCF9C.  If it
     * is zero the lifted body allocates/initialises it; decline natively. */
    status = nl_read32(mem, (uint32_t)T39_NL_SINGLETON_VA, &singleton);
    if (status != T39_NL_OK) {
        result->status = status;
        return 0u;
    }
    if (singleton == 0u) {
        result->status = T39_NL_ERR_UNSUPPORTED;
        return 0u;
    }
    base64 = (uint64_t)singleton + (uint64_t)offset;
    if (base64 > 0xFFFFFFFFULL) {
        result->status = T39_NL_ERR_OVERFLOW;
        return 0u;
    }
    table_base = (uint32_t)base64;

    /* 0x0046264D..0x00462679: zeroed 0x80 buffer + bounded copy. */
    status = nl_read_cstr(mem, query_va, path, &path_len);
    if (status != T39_NL_OK) {
        result->status = status;
        return 0u;
    }

    /* 0x00462687 b04_save_file_scan(buffer, 0) enters side effects when '['
     * exists; 0x00462693 _mbsstr(buffer, "/") enters b04_save_record_full
     * mutation when '/' exists.  Both are unsupported without write hooks. */
    for (i = 0u; i < path_len; ++i) {
        if (path[i] == 0x2Fu || path[i] == 0x5Bu) {   /* '/' or '[' */
            result->status = T39_NL_ERR_UNSUPPORTED;
            return 0u;
        }
    }

    (void)t39_nl_lookup_table(mem, table_base, count, path, path_len,
                              config, result);
    if (result->found != 0)
        return result->record_va;
    return 0u;
}
