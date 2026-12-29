#include "t39_native_objpath.h"

#include <string.h>

/*
 * Lift cross-reference map (generated/startup_lifted.c):
 *
 *   172371-172534 / 0044C6F0..C7A6  b04_object_tree_resolve_path
 *   172566-172847 / 0044C7B0..C8B2  b04_object_tree_find_child
 *   172854-173...  / 0045FE30..6022D b04_object_tree_find_global
 *   35213-35482   / 00414840..4932  b04_path_compare
 *
 * 0x0044C6F0:
 *   ebp = arg0 (node candidate list head), esi = arg1 (path), buf[0x80].
 *   ebp == 0 -> return 0.  esi == 0 or *esi == 0 -> return 0.
 *   *esi == '@' -> return b04_object_tree_find_global(esi + 1).
 *   Otherwise copy bytes until '/' or NUL into a zeroed 0x80-byte buffer,
 *   call 0x0044C7B0(ebp, buffer).  On hit:
 *     *esi == NUL -> return child.
 *     esi++ ; *esi == NUL -> return child.
 *     child = [child+0x12D8]; if 0 return 0; else loop.
 *
 * 0x0044C7B0:
 *   node == 0 or *segment == 0 -> return 0.
 *   Scan segment for the first '*'.  When none, call 0x00414840(node,
 *   segment), which compares both C strings at offset 0 and returns 1 only
 *   for non-empty byte-identical strings.  When one exists at index k,
 *   compare the candidate node's first k key bytes at offset 0 with the
 *   segment prefix (k == 0 matches the first candidate without reading its
 *   key; bytes after '*' are ignored and no NUL is needed).  On hit return
 *   node; otherwise walk node = [node+0x12D4] until 0.
 *
 * 0x00414840:
 *   strcmp-style equality, but returns 1 only when lengths equal and bytes
 *   equal AND both non-empty (empty/NULL returns 0).
 *
 * 0x0045FE30 (global object lookup for a path segment beginning with '@'):
 *   head = [0x55E768] if [0x5D4040] == 0x190 else [0x55E74C].
 *   If a '*' occurs anywhere in the argument, take the wildcard branch
 *   before any '/' handling: walk nodes via [node+0x18], object pointer is
 *   [node+0x0C], name is object+0x100, and return the first nonzero object
 *   pointer whose name starts with the bytes before the first '*'.
 *   Otherwise, if a '/' occurs, walk the same list for an object whose full
 *   name equals the bytes before the first '/'; on a hit recursively call
 *   0x0044C6F0(object->[0x12D8], tail-after-'/') and return its result.
 *   Otherwise walk for an object whose full name equals the whole argument
 *   and return its object pointer.  A zero object pointer returns 0 at once.
 *   Arguments starting with '$' or '#' (with no '*') enter b04_script_path
 *   and rewrite guest memory; those are declined as unsupported here.
 */

static void op_result_reset(T39OpResult *result)
{
    if (result == NULL)
        return;
    result->status = T39_OP_OK;
    result->result_va = 0u;
    result->segments_resolved = 0u;
    result->nodes_compared = 0u;
    result->path_len = 0u;
    result->global_compared = 0u;
}

static int op_mem_ok(const T39OpMemory *mem)
{
    return mem != NULL &&
           mem->range_ok != NULL &&
           mem->read8 != NULL &&
           mem->read32 != NULL;
}

static int op_range_ok(const T39OpMemory *mem, uint32_t va, uint32_t size)
{
    uint64_t end;

    if (mem == NULL || mem->range_ok == NULL)
        return 0;
    end = (uint64_t)va + (uint64_t)size;
    if (end > 0x100000000ULL)
        return 0;
    return mem->range_ok(mem->ctx, va, size) != 0;
}

static T39OpStatus op_read8(const T39OpMemory *mem, uint32_t va,
                            uint8_t *out_value)
{
    if (!op_range_ok(mem, va, 1u))
        return T39_OP_ERR_UNMAPPED;
    *out_value = mem->read8(mem->ctx, va);
    return T39_OP_OK;
}

static T39OpStatus op_read32(const T39OpMemory *mem, uint32_t va,
                             uint32_t *out_value)
{
    if (!op_range_ok(mem, va, 4u))
        return T39_OP_ERR_UNMAPPED;
    *out_value = mem->read32(mem->ctx, va);
    return T39_OP_OK;
}

/* Validate base + offset without wrapping the 32-bit guest address space. */
static T39OpStatus op_add_offset(uint32_t base, uint32_t offset,
                                 uint32_t *out_va)
{
    uint64_t sum = (uint64_t)base + (uint64_t)offset;

    if (sum > 0xFFFFFFFFULL)
        return T39_OP_ERR_OVERFLOW;
    *out_va = (uint32_t)sum;
    return T39_OP_OK;
}

static T39OpStatus op_read32_offset(const T39OpMemory *mem, uint32_t base,
                                    uint32_t offset, uint32_t *out_value)
{
    uint32_t va = 0u;
    T39OpStatus status = op_add_offset(base, offset, &va);

    if (status != T39_OP_OK)
        return status;
    return op_read32(mem, va, out_value);
}

/*
 * Compare len guest bytes at va against host expected bytes.  One range_ok
 * call validates a contiguous chunk; a chunk that crosses a mapping
 * boundary falls back to per-byte validation so a valid short span across
 * adjacent mappings still resolves exactly.  Stops at the first mismatch
 * like the lifted byte/dword compare.  Address overflow is unhandled.
 */
static T39OpStatus op_compare_bytes(const T39OpMemory *mem, uint32_t va,
                                    const uint8_t *expected, uint32_t len,
                                    int *out_equal)
{
    uint32_t pos = 0u;
    uint8_t chunk_buf[0x80];

    *out_equal = 1;
    while (pos < len) {
        uint64_t at64 = (uint64_t)va + (uint64_t)pos;
        uint32_t chunk = len - pos;
        uint32_t i;

        if (at64 > 0xFFFFFFFFULL)
            return T39_OP_ERR_OVERFLOW;
        if (chunk > (uint32_t)sizeof(chunk_buf))
            chunk = (uint32_t)sizeof(chunk_buf);

        if (op_range_ok(mem, (uint32_t)at64, chunk)) {
            for (i = 0u; i < chunk; ++i) {
                uint64_t p64 = at64 + (uint64_t)i;
                uint8_t c;

                if (p64 > 0xFFFFFFFFULL)
                    return T39_OP_ERR_OVERFLOW;
                c = mem->read8(mem->ctx, (uint32_t)p64);
                if (c != expected[pos + i]) {
                    *out_equal = 0;
                    return T39_OP_OK;
                }
            }
        } else {
            for (i = 0u; i < chunk; ++i) {
                uint64_t p64 = at64 + (uint64_t)i;
                uint8_t c = 0u;
                T39OpStatus status;

                if (p64 > 0xFFFFFFFFULL)
                    return T39_OP_ERR_OVERFLOW;
                status = op_read8(mem, (uint32_t)p64, &c);
                if (status != T39_OP_OK)
                    return status;
                if (c != expected[pos + i]) {
                    *out_equal = 0;
                    return T39_OP_OK;
                }
            }
        }
        pos += chunk;
    }
    return T39_OP_OK;
}

/*
 * Bounded read of a guest NUL-terminated byte string.  The original
 * 0x00414840 / node-key comparison is unbounded, but all proven structures
 * carry a NUL inside 0x80 bytes (frame segment buffer / node key field).
 * Missing NUL within cap is fail-closed PATH_LIMIT.  A contiguous chunk is
 * validated with one range_ok call; a chunk crossing a boundary falls back
 * to per-byte validation so NUL before the boundary still succeeds.
 */
static T39OpStatus op_read_cstr(const T39OpMemory *mem, uint32_t va,
                                uint8_t *buf, uint32_t cap,
                                uint32_t *out_len)
{
    uint32_t pos = 0u;

    while (pos < cap) {
        uint64_t at64 = (uint64_t)va + (uint64_t)pos;
        uint32_t chunk = cap - pos;
        uint32_t i;

        if (at64 > 0xFFFFFFFFULL)
            return T39_OP_ERR_OVERFLOW;

        if (op_range_ok(mem, (uint32_t)at64, chunk)) {
            for (i = 0u; i < chunk; ++i) {
                uint64_t p64 = at64 + (uint64_t)i;
                uint8_t c;

                if (p64 > 0xFFFFFFFFULL)
                    return T39_OP_ERR_OVERFLOW;
                c = mem->read8(mem->ctx, (uint32_t)p64);
                if (c == 0u) {
                    buf[pos + i] = 0u;
                    *out_len = pos + i;
                    return T39_OP_OK;
                }
                buf[pos + i] = c;
            }
        } else {
            for (i = 0u; i < chunk; ++i) {
                uint64_t p64 = at64 + (uint64_t)i;
                uint8_t c = 0u;
                T39OpStatus status;

                if (p64 > 0xFFFFFFFFULL)
                    return T39_OP_ERR_OVERFLOW;
                status = op_read8(mem, (uint32_t)p64, &c);
                if (status != T39_OP_OK)
                    return status;
                if (c == 0u) {
                    buf[pos + i] = 0u;
                    *out_len = pos + i;
                    return T39_OP_OK;
                }
                buf[pos + i] = c;
            }
        }
        pos += chunk;
    }
    *out_len = cap;
    return T39_OP_ERR_PATH_LIMIT;
}

static uint32_t op_chain_limit(const T39OpConfig *config)
{
    if (config != NULL && config->max_chain != 0u) {
        if (config->max_chain > (uint32_t)T39_OP_MAX_CHAIN)
            return 0u;
        return config->max_chain;
    }
    return (uint32_t)T39_OP_MAX_CHAIN;
}

typedef struct T39OpRun {
    const T39OpMemory *mem;
    uint32_t limit;
    T39OpResult *result;
} T39OpRun;

static T39OpStatus op_resolve_run(T39OpRun *run, uint32_t node_va,
                                  const uint8_t *path, uint32_t path_len,
                                  uint32_t depth, uint32_t *out_va);
static T39OpStatus op_find_global_run(T39OpRun *run, const uint8_t *arg,
                                      uint32_t arg_len, uint32_t depth,
                                      uint32_t *out_va);

/* Exact 0x0044C7B0 including its '*' prefix branch. */
static T39OpStatus op_find_child_run(T39OpRun *run, uint32_t node_va,
                                     const uint8_t *segment,
                                     uint32_t segment_len, uint32_t *out_child)
{
    const T39OpMemory *mem = run->mem;
    uint32_t candidate = node_va;
    uint32_t steps = 0u;
    int wildcard = 0;
    uint32_t prefix_len = 0u;
    uint32_t i;

    *out_child = 0u;
    if (node_va == 0u)
        return T39_OP_OK;
    if (segment_len == 0u)
        return T39_OP_OK;
    if (segment_len >= (uint32_t)T39_OP_SEGMENT_CAP)
        return T39_OP_ERR_PATH_LIMIT;

    for (i = 0u; i < segment_len; ++i) {
        if (segment[i] == 0u)
            return T39_OP_ERR_ARGUMENT;
        if (segment[i] == (uint8_t)'*') {
            wildcard = 1;
            prefix_len = i;
            break;
        }
    }

    while (candidate != 0u) {
        T39OpStatus status;

        if (steps >= run->limit)
            return T39_OP_ERR_CHAIN_LIMIT;
        ++steps;
        run->result->nodes_compared += 1u;

        if (wildcard) {
            if (prefix_len == 0u) {
                *out_child = candidate;
                return T39_OP_OK;
            }
            {
                int equal = 0;
                status = op_compare_bytes(mem, candidate, segment,
                                          prefix_len, &equal);
                if (status != T39_OP_OK)
                    return status;
                if (equal) {
                    *out_child = candidate;
                    return T39_OP_OK;
                }
            }
        } else {
            uint8_t key[T39_OP_NODE_KEY_CAP];
            uint32_t key_len = 0u;
            uint32_t key_va = 0u;

            status = op_add_offset(candidate,
                                   (uint32_t)T39_OP_NODE_KEY_OFFSET, &key_va);
            if (status != T39_OP_OK)
                return status;
            status = op_read_cstr(mem, key_va, key,
                                  (uint32_t)T39_OP_NODE_KEY_CAP, &key_len);
            if (status != T39_OP_OK)
                return status;
            /* 0x00414840: non-empty exact byte equality. */
            if (key_len == segment_len && segment_len != 0u &&
                memcmp(key, segment, (size_t)segment_len) == 0) {
                *out_child = candidate;
                return T39_OP_OK;
            }
        }

        /* 0x0044C894: walk sibling link at +0x12D4. */
        status = op_read32_offset(mem, candidate,
                                  (uint32_t)T39_OP_NODE_NEXT_SIBLING_OFFSET,
                                  &candidate);
        if (status != T39_OP_OK)
            return status;
    }
    return T39_OP_OK;
}

static T39OpStatus op_find_global_run(T39OpRun *run, const uint8_t *arg,
                                      uint32_t arg_len, uint32_t depth,
                                      uint32_t *out_va)
{
    const T39OpMemory *mem = run->mem;
    uint32_t flag_value = 0u;
    uint32_t head_slot = 0u;
    uint32_t head = 0u;
    uint32_t star = arg_len;
    uint32_t slash = arg_len;
    uint32_t i;
    uint8_t obj_name[T39_OP_OBJECT_NAME_CAP];
    T39OpStatus status;

    *out_va = 0u;
    if (depth > (uint32_t)T39_OP_MAX_RECURSION)
        return T39_OP_ERR_PATH_LIMIT;

    status = op_read32(mem, (uint32_t)T39_OP_GLOBAL_FLAG_VA, &flag_value);
    if (status != T39_OP_OK)
        return status;
    head_slot = (flag_value == (uint32_t)T39_OP_GLOBAL_FLAG_MAGIC)
                    ? (uint32_t)T39_OP_GLOBAL_HEAD_ALT_VA
                    : (uint32_t)T39_OP_GLOBAL_HEAD_VA;
    status = op_read32(mem, head_slot, &head);
    if (status != T39_OP_OK)
        return status;

    /* 0x0045FE30 calls strstr(arg, "*") before strstr(arg, "/"). */
    for (i = 0u; i < arg_len; ++i) {
        if (arg[i] == (uint8_t)'*') {
            star = i;
            break;
        }
    }

    if (star < arg_len) {
        uint32_t cur = head;
        uint32_t steps = 0u;

        if (cur == 0u)
            return T39_OP_OK;
        for (;;) {
            uint32_t obj = 0u;

            if (steps >= run->limit)
                return T39_OP_ERR_CHAIN_LIMIT;
            ++steps;
            run->result->global_compared += 1u;
            status = op_read32_offset(mem, cur,
                                      (uint32_t)T39_OP_GLOBAL_NODE_OBJ_OFFSET,
                                      &obj);
            if (status != T39_OP_OK)
                return status;
            if (obj == 0u)
                return T39_OP_OK;
            if (star == 0u) {
                *out_va = obj;
                return T39_OP_OK;
            }
            {
                uint32_t name_va = 0u;
                int equal = 0;

                status = op_add_offset(obj,
                                       (uint32_t)T39_OP_OBJECT_NAME_OFFSET,
                                       &name_va);
                if (status != T39_OP_OK)
                    return status;
                status = op_compare_bytes(mem, name_va, arg, star, &equal);
                if (status != T39_OP_OK)
                    return status;
                if (equal) {
                    *out_va = obj;
                    return T39_OP_OK;
                }
            }
            status = op_read32_offset(mem, cur,
                                      (uint32_t)T39_OP_GLOBAL_NODE_NEXT_OFFSET,
                                      &cur);
            if (status != T39_OP_OK)
                return status;
            if (cur == 0u)
                return T39_OP_OK;
        }
    }

    for (i = 0u; i < arg_len; ++i) {
        if (arg[i] == (uint8_t)'/') {
            slash = i;
            break;
        }
    }

    if (slash < arg_len) {
        uint32_t prefix_len = slash;
        uint32_t cur = head;
        uint32_t steps = 0u;

        if (arg_len > 0u && (arg[0] == (uint8_t)'$' ||
                             arg[0] == (uint8_t)'#'))
            return T39_OP_ERR_UNSUPPORTED;
        if (cur == 0u)
            return T39_OP_OK;
        for (;;) {
            uint32_t obj = 0u;
            uint32_t name_va = 0u;
            uint32_t name_len = 0u;
            int match = 0;

            if (steps >= run->limit)
                return T39_OP_ERR_CHAIN_LIMIT;
            ++steps;
            run->result->global_compared += 1u;
            status = op_read32_offset(mem, cur,
                                      (uint32_t)T39_OP_GLOBAL_NODE_OBJ_OFFSET,
                                      &obj);
            if (status != T39_OP_OK)
                return status;
            if (obj == 0u)
                return T39_OP_OK;
            status = op_add_offset(obj,
                                   (uint32_t)T39_OP_OBJECT_NAME_OFFSET,
                                   &name_va);
            if (status != T39_OP_OK)
                return status;
            /* 0x0045FE30 compares the prefix, then computes strlen(name)
             * and requires the full object name length to equal it. */
            status = op_read_cstr(mem, name_va, obj_name,
                                  (uint32_t)T39_OP_OBJECT_NAME_CAP,
                                  &name_len);
            if (status != T39_OP_OK)
                return status;
            if (name_len == prefix_len &&
                (prefix_len == 0u ||
                 memcmp(obj_name, arg, (size_t)prefix_len) == 0))
                match = 1;
            if (match) {
                uint32_t tail_len = arg_len - slash - 1u;
                uint32_t first_child = 0u;

                if (tail_len >= (uint32_t)T39_OP_SEGMENT_CAP)
                    return T39_OP_ERR_PATH_LIMIT;
                status = op_read32_offset(
                    mem, obj, (uint32_t)T39_OP_OBJECT_FIRST_CHILD_OFFSET,
                    &first_child);
                if (status != T39_OP_OK)
                    return status;
                return op_resolve_run(run, first_child, arg + slash + 1u,
                                      tail_len, depth + 1u, out_va);
            }
            status = op_read32_offset(mem, cur,
                                      (uint32_t)T39_OP_GLOBAL_NODE_NEXT_OFFSET,
                                      &cur);
            if (status != T39_OP_OK)
                return status;
            if (cur == 0u)
                return T39_OP_OK;
        }
    }

    /* No '*' and no '/': exact global object name lookup. */
    if (arg_len > 0u && (arg[0] == (uint8_t)'$' ||
                         arg[0] == (uint8_t)'#'))
        return T39_OP_ERR_UNSUPPORTED;
    {
        uint32_t cur = head;
        uint32_t steps = 0u;

        if (cur == 0u)
            return T39_OP_OK;
        for (;;) {
            uint32_t obj = 0u;

            if (steps >= run->limit)
                return T39_OP_ERR_CHAIN_LIMIT;
            ++steps;
            run->result->global_compared += 1u;
            status = op_read32_offset(mem, cur,
                                      (uint32_t)T39_OP_GLOBAL_NODE_OBJ_OFFSET,
                                      &obj);
            if (status != T39_OP_OK)
                return status;
            if (obj == 0u)
                return T39_OP_OK;
            if (arg_len > 0u) {
                uint32_t name_va = 0u;
                uint32_t name_len = 0u;

                status = op_add_offset(obj,
                                       (uint32_t)T39_OP_OBJECT_NAME_OFFSET,
                                       &name_va);
                if (status != T39_OP_OK)
                    return status;
                /* 0x00414840 scans both C-string lengths before comparing;
                 * arg_len > 0 means the object name is non-empty and must
                 * be exactly arg_len bytes long. */
                status = op_read_cstr(mem, name_va, obj_name,
                                      (uint32_t)T39_OP_OBJECT_NAME_CAP,
                                      &name_len);
                if (status != T39_OP_OK)
                    return status;
                if (name_len == arg_len &&
                    memcmp(obj_name, arg, (size_t)arg_len) == 0) {
                    *out_va = obj;
                    return T39_OP_OK;
                }
            }
            status = op_read32_offset(mem, cur,
                                      (uint32_t)T39_OP_GLOBAL_NODE_NEXT_OFFSET,
                                      &cur);
            if (status != T39_OP_OK)
                return status;
            if (cur == 0u)
                return T39_OP_OK;
        }
    }
}

static T39OpStatus op_resolve_run(T39OpRun *run, uint32_t node_va,
                                  const uint8_t *path, uint32_t path_len,
                                  uint32_t depth, uint32_t *out_va)
{
    const T39OpMemory *mem = run->mem;
    uint32_t current = node_va;
    uint32_t pos = 0u;

    *out_va = 0u;
    if (depth > (uint32_t)T39_OP_MAX_RECURSION)
        return T39_OP_ERR_PATH_LIMIT;
    if (node_va == 0u)
        return T39_OP_OK;
    if (path_len == 0u)
        return T39_OP_OK;

    for (;;) {
        uint32_t seg_start;
        uint32_t seg_len;
        uint32_t child = 0u;
        uint32_t i;
        int delimiter;
        T39OpStatus status;

        if (pos >= path_len)
            return T39_OP_OK;

        /* Every segment start checks '@' in the lifted loop. */
        if (path[pos] == (uint8_t)'@') {
            return op_find_global_run(run, path + pos + 1u,
                                      path_len - pos - 1u, depth + 1u,
                                      out_va);
        }

        seg_start = pos;
        while (pos < path_len && path[pos] != (uint8_t)'/')
            ++pos;
        seg_len = pos - seg_start;
        delimiter = (pos < path_len) ? 1 : 0;

        if (seg_len >= (uint32_t)T39_OP_SEGMENT_CAP)
            return T39_OP_ERR_PATH_LIMIT;
        for (i = 0u; i < seg_len; ++i) {
            if (path[seg_start + i] == 0u)
                return T39_OP_ERR_ARGUMENT;
        }
        if (seg_len == 0u)
            return T39_OP_OK;

        status = op_find_child_run(run, current, path + seg_start, seg_len,
                                   &child);
        if (status != T39_OP_OK)
            return status;
        if (child == 0u)
            return T39_OP_OK;
        run->result->segments_resolved += 1u;

        if (!delimiter) {
            *out_va = child;
            return T39_OP_OK;
        }

        /* Trailing '/' returns the found child. */
        pos = seg_start + seg_len + 1u;
        if (pos >= path_len) {
            *out_va = child;
            return T39_OP_OK;
        }

        /* Descend to [child+0x12D8] before checking the next segment. */
        {
            uint32_t first_child = 0u;
            status = op_read32_offset(
                mem, child, (uint32_t)T39_OP_NODE_FIRST_CHILD_OFFSET,
                &first_child);
            if (status != T39_OP_OK)
                return status;
            if (first_child == 0u)
                return T39_OP_OK;
            current = first_child;
        }
    }
}

const char *t39_op_status_name(T39OpStatus status)
{
    switch (status) {
    case T39_OP_OK:
        return "ok";
    case T39_OP_ERR_ARGUMENT:
        return "argument";
    case T39_OP_ERR_UNMAPPED:
        return "unmapped";
    case T39_OP_ERR_OVERFLOW:
        return "overflow";
    case T39_OP_ERR_PATH_LIMIT:
        return "path_limit";
    case T39_OP_ERR_CHAIN_LIMIT:
        return "chain_limit";
    case T39_OP_ERR_UNSUPPORTED:
        return "unsupported";
    default:
        return "unknown";
    }
}

int t39_op_find_child_44C7B0(const T39OpMemory *mem, uint32_t node_va,
                             const uint8_t *segment, uint32_t segment_len,
                             const T39OpConfig *config, T39OpResult *out)
{
    T39OpResult local;
    T39OpResult *result = (out != NULL) ? out : &local;
    T39OpRun run;
    uint32_t limit = op_chain_limit(config);
    uint32_t child = 0u;
    T39OpStatus status;

    op_result_reset(result);
    if (!op_mem_ok(mem) || (segment == NULL && segment_len != 0u)) {
        result->status = T39_OP_ERR_ARGUMENT;
        return 0;
    }
    if (limit == 0u) {
        result->status = T39_OP_ERR_CHAIN_LIMIT;
        return 0;
    }
    result->path_len = segment_len;

    run.mem = mem;
    run.limit = limit;
    run.result = result;
    status = op_find_child_run(&run, node_va, segment, segment_len, &child);
    if (status != T39_OP_OK) {
        result->status = status;
        return 0;
    }
    result->status = T39_OP_OK;
    result->result_va = child;
    return 1;
}

int t39_op_resolve_path_bytes(const T39OpMemory *mem, uint32_t node_va,
                              const uint8_t *path, uint32_t path_len,
                              const T39OpConfig *config, T39OpResult *out)
{
    T39OpResult local;
    T39OpResult *result = (out != NULL) ? out : &local;
    T39OpRun run;
    uint32_t limit = op_chain_limit(config);
    uint32_t value = 0u;
    uint32_t i;
    T39OpStatus status;

    op_result_reset(result);
    if (!op_mem_ok(mem) || (path == NULL && path_len != 0u)) {
        result->status = T39_OP_ERR_ARGUMENT;
        return 0;
    }
    if (limit == 0u) {
        result->status = T39_OP_ERR_CHAIN_LIMIT;
        return 0;
    }
    if (path_len > (uint32_t)T39_OP_PATH_CAP) {
        result->status = T39_OP_ERR_PATH_LIMIT;
        return 0;
    }
    result->path_len = path_len;

    /* 0x0044C6F0 checks the node pointer before dereferencing the path. */
    if (node_va == 0u) {
        result->status = T39_OP_OK;
        result->result_va = 0u;
        return 1;
    }
    if (path_len == 0u) {
        result->status = T39_OP_OK;
        result->result_va = 0u;
        return 1;
    }
    for (i = 0u; i < path_len; ++i) {
        if (path[i] == 0u) {
            result->status = T39_OP_ERR_ARGUMENT;
            return 0;
        }
    }

    run.mem = mem;
    run.limit = limit;
    run.result = result;
    status = op_resolve_run(&run, node_va, path, path_len, 0u, &value);
    if (status != T39_OP_OK) {
        result->status = status;
        return 0;
    }
    result->status = T39_OP_OK;
    result->result_va = value;
    return 1;
}

int t39_op_resolve_path_44C6F0(const T39OpMemory *mem, uint32_t node_va,
                               uint32_t path_va, const T39OpConfig *config,
                               T39OpResult *out)
{
    T39OpResult local;
    T39OpResult *result = (out != NULL) ? out : &local;
    uint8_t path[T39_OP_PATH_CAP];
    uint32_t path_len = 0u;
    uint32_t limit = op_chain_limit(config);
    uint32_t value = 0u;
    T39OpRun run;
    T39OpStatus status;

    op_result_reset(result);
    if (!op_mem_ok(mem)) {
        result->status = T39_OP_ERR_ARGUMENT;
        return 0;
    }
    if (limit == 0u) {
        result->status = T39_OP_ERR_CHAIN_LIMIT;
        return 0;
    }

    /* 0x0044C6F0 checks arg0 (node) before arg1 (path). */
    if (node_va == 0u) {
        result->status = T39_OP_OK;
        result->result_va = 0u;
        return 1;
    }
    if (path_va == 0u) {
        result->status = T39_OP_OK;
        result->result_va = 0u;
        return 1;
    }

    status = op_read_cstr(mem, path_va, path, (uint32_t)T39_OP_PATH_CAP,
                          &path_len);
    if (status != T39_OP_OK) {
        result->status = status;
        return 0;
    }
    result->path_len = path_len;
    if (path_len == 0u) {
        result->status = T39_OP_OK;
        result->result_va = 0u;
        return 1;
    }

    run.mem = mem;
    run.limit = limit;
    run.result = result;
    status = op_resolve_run(&run, node_va, path, path_len, 0u, &value);
    if (status != T39_OP_OK) {
        result->status = status;
        return 0;
    }
    result->status = T39_OP_OK;
    result->result_va = value;
    return 1;
}
