#ifndef B04_T39_NATIVE_OBJPATH_H
#define B04_T39_NATIVE_OBJPATH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Standalone read-only C11 native accelerator for 0x0044C6F0
 * (b04_object_tree_resolve_path), including its exact read-only '@' and '*'
 * branches.
 *
 * Source of truth: generated/startup_lifted.c
 *   - b04_object_tree_resolve_path  0x0044C6F0-0x0044C7A6
 *   - b04_object_tree_find_child    0x0044C7B0-0x0044C8B2
 *   - b04_path_compare              0x00414840-0x00414932
 *   - b04_object_tree_find_global   0x0045FE30-0x0046022D
 *
 * The lifted 0x0044C6F0 is a cdecl resolver with two stack arguments:
 *   arg0 = first node candidate at the current level
 *   arg1 = NUL-terminated path string
 *
 * Exact proven read-only subset reproduced here:
 *   - A zero arg0 returns 0 before touching arg1.
 *   - A zero arg1, empty path, or an empty segment ('/' first or '//')
 *     returns 0.
 *   - At the start of every segment a leading '@' enters the side-effecting
 *     global lookup 0x0045FE30 with the rest of the path:
 *       * In 0x0045FE30 the global root slot is selected by
 *         [0x005D4040] == 0x190 (0x0055E768) or not (0x0055E74C).
 *       * A '*' anywhere in the argument takes precedence over '/': scan the
 *         global list whose object is [node+0x0C] and next is [node+0x18],
 *         returning the first object pointer [node+0x0C] whose name at
 *         object+0x100 starts with the bytes before the first '*'.  A zero
 *         prefix returns the first object; a zero object pointer returns 0.
 *       * Otherwise, if '/' is present, a non-'$'/'#' argument searches the
 *         same list for an object whose full name equals the bytes before
 *         the first '/'; on a hit it recursively resolves the remaining
 *         path after '/' starting at object->[+0x12D8] and returns that
 *         result.  A zero object pointer returns 0 immediately.
 *       * Otherwise (no '*' and no '/'), a non-'$'/'#' argument searches for
 *         an object whose full name equals the whole argument and returns
 *         the object pointer; a zero object pointer returns 0 immediately.
 *       * Arguments beginning with '$' or '#' (when no '*' is present)
 *         enter b04_script_path and rewrite guest memory.  That is not a
 *         read-only proven edge, so this module declines it
 *         (T39_OP_ERR_UNSUPPORTED) and the lifted body handles it.
 *     The returned value of the global lookup is returned directly by
 *     0x0044C6F0 (an object pointer for bare/wildcard names, or a tree
 *     resolution result for a '/' tail).
 *   - A '*' anywhere in a non-'@' segment enters 0x0044C7B0's wildcard
 *     branch: let k be the index of the first '*'.  Each candidate in the
 *     sibling chain at +0x12D4 matches when its first k key bytes at offset
 *     0 equal segment[0..k); k == 0 matches the first candidate without
 *     reading its key.  Bytes after '*' are ignored and the node key does
 *     not need a NUL for this prefix compare.
 *   - Without '*', 0x0044C7B0 compares the candidate node's C string at
 *     offset +0 (0x00414840: both non-empty, same length, byte-identical)
 *     and walks the sibling chain at +0x12D4.
 *   - On a child hit, 0x0044C6F0 returns it if the delimiter is NUL; a
 *     trailing '/' followed by NUL also returns it.  For another segment it
 *     reads the found node's first child at +0x12D8 (returning 0 when null)
 *     and repeats.  That descent happens before checking a leading '@' of
 *     the next segment, exactly like the lifted control flow.
 *
 * Guest memory is supplied through range_ok/read8/read32 callbacks.  There
 * are no write callbacks, no allocation, no global mutable state and no
 * guest writes.  range_ok may be called once per contiguous chunk (with
 * per-byte fallback only when a chunk crosses a boundary), so a caller can
 * back it with a fast availability query instead of a per-byte range-name
 * lookup.  Any edge not proven identical (unmapped memory, a segment or
 * node key without a NUL inside the original 0x80-byte budget, chain or
 * recursion limits, address overflow, '$'/'#' global arguments, or an
 * embedded NUL in host bytes) returns unhandled so the caller runs lifted
 * 0x0044C6F0 unchanged.
 */

enum {
    T39_OP_NODE_KEY_OFFSET = 0u,
    T39_OP_NODE_NEXT_SIBLING_OFFSET = 0x12D4u,
    T39_OP_NODE_FIRST_CHILD_OFFSET = 0x12D8u,
    T39_OP_SEGMENT_CAP = 0x80u,     /* original 0x80-byte frame buffer */
    T39_OP_SEGMENT_MAX = 0x7Fu,     /* chars plus NUL must fit in 0x80 */
    T39_OP_NODE_KEY_CAP = 0x80u,    /* node key field at offset 0 */
    T39_OP_PATH_CAP = 0x400u,       /* fail-closed guest path scan bound */
    T39_OP_OBJECT_NAME_CAP = 0x400u, /* fail-closed global object-name scan */
    T39_OP_MAX_CHAIN = 0x10000u,    /* fail-closed candidate scan bound */
    T39_OP_MAX_RECURSION = 32u,     /* fail-closed '@' recursion bound */

    T39_OP_GLOBAL_FLAG_VA = 0x005D4040u,
    T39_OP_GLOBAL_FLAG_MAGIC = 0x190u,
    T39_OP_GLOBAL_HEAD_VA = 0x0055E74Cu,
    T39_OP_GLOBAL_HEAD_ALT_VA = 0x0055E768u,
    T39_OP_GLOBAL_NODE_OBJ_OFFSET = 0x0Cu,
    T39_OP_GLOBAL_NODE_NEXT_OFFSET = 0x18u,
    T39_OP_OBJECT_NAME_OFFSET = 0x100u,
    T39_OP_OBJECT_FIRST_CHILD_OFFSET = 0x12D8u
};

typedef struct T39OpMemory {
    void *ctx;
    /* Nonzero when [va, va + size) is readable guest memory.  The module
     * never calls read8/read32 unless this callback accepted the access. */
    int (*range_ok)(void *ctx, uint32_t va, uint32_t size);
    uint8_t (*read8)(void *ctx, uint32_t va);
    uint32_t (*read32)(void *ctx, uint32_t va);
} T39OpMemory;

typedef struct T39OpConfig {
    /* 0 selects T39_OP_MAX_CHAIN.  Values above T39_OP_MAX_CHAIN are
     * rejected as unhandled with T39_OP_ERR_CHAIN_LIMIT. */
    uint32_t max_chain;
} T39OpConfig;

typedef enum T39OpStatus {
    T39_OP_OK = 0,           /* handled; result_va is the exact lifted EAX */
    T39_OP_ERR_ARGUMENT,
    T39_OP_ERR_UNMAPPED,
    T39_OP_ERR_OVERFLOW,
    T39_OP_ERR_PATH_LIMIT,
    T39_OP_ERR_CHAIN_LIMIT,
    T39_OP_ERR_UNSUPPORTED
} T39OpStatus;

typedef struct T39OpResult {
    T39OpStatus status;
    uint32_t result_va;        /* exact EAX when status == T39_OP_OK */
    uint32_t segments_resolved;
    uint32_t nodes_compared;   /* tree candidates examined across the call */
    uint32_t path_len;         /* accepted path bytes before NUL */
    uint32_t global_compared;  /* global-list candidates examined */
} T39OpResult;

const char *t39_op_status_name(T39OpStatus status);

/*
 * Resolve one segment against the sibling chain beginning at node_va,
 * exactly like 0x0044C7B0, including both the exact and '*' wildcard
 * branches.  Returns 1 when handled (status == T39_OP_OK; result_va is the
 * matching node or 0 on miss).  Returns 0 when unhandled; caller must fall
 * back to the lifted 0x0044C7B0/0x0044C6F0.
 */
int t39_op_find_child_44C7B0(const T39OpMemory *mem, uint32_t node_va,
                             const uint8_t *segment, uint32_t segment_len,
                             const T39OpConfig *config, T39OpResult *out);

/*
 * Resolve a host path (path_len bytes, no embedded NUL) against node_va,
 * including '@' global-prefix and '*' wildcard segments.  Returns 1 when
 * handled (status == T39_OP_OK and result_va is the exact 0x0044C6F0 return
 * value); returns 0 when unhandled.
 */
int t39_op_resolve_path_bytes(const T39OpMemory *mem, uint32_t node_va,
                              const uint8_t *path, uint32_t path_len,
                              const T39OpConfig *config, T39OpResult *out);

/*
 * Native replacement/accelerator entry for 0x0044C6F0.
 * Reads the guest NUL-terminated path at path_va through the memory
 * callbacks, then applies the proven subset above.  Returns 1 when handled
 * (status == T39_OP_OK and result_va is the exact EAX, possibly 0 on a
 * proven miss); returns 0 with a non-OK status on any unhandled edge so the
 * original lifted 0x0044C6F0 executes.
 */
int t39_op_resolve_path_44C6F0(const T39OpMemory *mem, uint32_t node_va,
                               uint32_t path_va, const T39OpConfig *config,
                               T39OpResult *out);

#ifdef __cplusplus
}
#endif

#endif /* B04_T39_NATIVE_OBJPATH_H */
