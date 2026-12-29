/*
 * rewrite_map.h - offline horizontal-text pre-rewrite with position mapping.
 *
 * Standalone C11 module for T42.1.  The conversion rules mirror
 * b04_horizontal_rewrite_script() in the repository root (version 1,
 * B04_HORIZONTAL_CACHE_ABI == 1); this module does not include or modify the
 * runtime implementation and does not read the environment, the game tree or
 * any archive.  Callers supply the original bytes, the story path and the
 * identity fields explicitly.
 *
 * Converted bytes are byte-for-byte identical to the runtime rewrite for the
 * same input, path predicate and direction flag.  Alongside the bytes the
 * module produces:
 *
 *   1. identity metadata: source_sha256, direction_flag, rewrite_rule_version
 *      and rewritten_flag;
 *   2. a bidirectional byte-offset map exposed as ordered RewriteSpan rows and
 *      orig_to_conv()/conv_to_orig() lookup helpers.
 *
 * Mapping convention
 * ------------------
 * - A REWRITE_SPAN_COPY row covers equal-length source and converted ranges,
 *   mapping every byte offset 1:1.
 * - A REWRITE_SPAN_TOKEN or REWRITE_SPAN_STATEMENT row covers one replaced
 *   token/statement.  Every converted byte produced by the replacement
 *   (including inserted bytes when conv_len > orig_len) maps back to the
 *   original statement/token start `orig_offset`; every original byte inside
 *   the replaced range maps forward to the replacement start `conv_offset`.
 *   The byte immediately after the replaced range (normally '(') is a copy
 *   row and therefore keeps its exact 1:1 position.
 * - Offset ranges are [0, size]; the end offset maps to the other end offset
 *   (original_size <-> byte_count).
 * - Rows partition [0, original_size) in original order and [0, byte_count)
 *   in converted order; no zero-length rows are emitted.
 *
 * Repeated conversion is guarded by metadata, not by byte heuristics: pass
 * the previous result's identity.rewritten_flag in
 * RewriteRequest.input_rewritten_flag and a non-zero value is rejected with
 * REWRITE_ERR_ALREADY_REWRITTEN before any output is produced.  A cached
 * result is checked with rewrite_map_validate(); source, direction or rule
 * version mismatches return explicit errors so the caller can invalidate and
 * rebuild instead of using a stale hit.
 */
#ifndef REWRITE_MAP_H
#define REWRITE_MAP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Must match B04_HORIZONTAL_CACHE_ABI for the mirrored rule table. */
#define REWRITE_RULE_VERSION 1u
#define REWRITE_SHA256_BYTES 32u

#define REWRITE_DIRECTION_VERTICAL 0u
#define REWRITE_DIRECTION_HORIZONTAL 1u

#define REWRITE_RULE_NONE 0xFFFFFFFFu
#define REWRITE_RULE_STATEMENT_RED 44u
#define REWRITE_RULE_STATEMENT_DARK 45u

typedef enum RewriteStatus {
    REWRITE_OK = 0,
    REWRITE_ERR_ARGUMENT = 1,
    REWRITE_ERR_NOMEM = 2,
    REWRITE_ERR_ALREADY_REWRITTEN = 3,
    REWRITE_ERR_SOURCE_MISMATCH = 4,
    REWRITE_ERR_DIRECTION_MISMATCH = 5,
    REWRITE_ERR_RULE_VERSION = 6,
    REWRITE_ERR_RULE_MISMATCH = 7,
    REWRITE_ERR_DIRECTION_INVALID = 8,
    REWRITE_ERR_OFFSET = 9,
    REWRITE_ERR_INTERNAL = 10
} RewriteStatus;

typedef enum RewriteSpanKind {
    REWRITE_SPAN_COPY = 0,
    REWRITE_SPAN_TOKEN = 1,
    REWRITE_SPAN_STATEMENT = 2
} RewriteSpanKind;

/* Versioned identity of one conversion result.  source_sha256 is always the
 * SHA-256 of the original (pre-rewrite) input bytes, including for a
 * pass-through/vertical result.  rewritten_flag is 1 only when at least one
 * token/statement was replaced, i.e. the converted bytes differ. */
typedef struct RewriteIdentity {
    uint8_t source_sha256[REWRITE_SHA256_BYTES];
    uint32_t direction_flag;
    uint32_t rewrite_rule_version;
    uint32_t rewritten_flag;
} RewriteIdentity;

typedef struct RewriteSpan {
    uint32_t orig_offset;
    uint32_t orig_len;
    uint32_t conv_offset;
    uint32_t conv_len;
    uint32_t kind;    /* RewriteSpanKind */
    uint32_t rule_id; /* token index 0..43 or statement id 44/45, NONE for copy */
} RewriteSpan;

typedef struct RewriteRequest {
    const char *guest_path;       /* story-script basename predicate; may be NULL */
    const uint8_t *source;        /* original bytes; may be NULL only when size == 0 */
    uint32_t source_size;
    uint32_t direction_flag;      /* REWRITE_DIRECTION_VERTICAL/HORIZONTAL */
    uint32_t rewrite_rule_version;/* must equal REWRITE_RULE_VERSION */
    uint32_t input_rewritten_flag;/* previous identity.rewritten_flag; 1 is rejected */
    const uint8_t *expected_source_sha256; /* optional 32-byte guard, NULL to skip */
} RewriteRequest;

typedef struct RewriteResult {
    uint8_t *bytes;      /* owned converted bytes, NUL-terminated at bytes[byte_count] */
    uint32_t byte_count; /* converted length, excluding the trailing NUL */
    uint32_t original_size;
    uint32_t changes;    /* number of token/statement replacements */
    RewriteIdentity identity;
    RewriteSpan *spans;  /* owned ordered mapping rows */
    uint32_t span_count;
    uint32_t span_capacity; /* internal allocation capacity */
} RewriteResult;

/* Compute SHA-256 over data[0..size).  out must hold 32 bytes. */
void rewrite_map_sha256(const uint8_t *data, size_t size, uint8_t out[REWRITE_SHA256_BYTES]);

/* Stable diagnostic name for a status value. */
const char *rewrite_map_status_name(RewriteStatus status);

/* Same basename test as b04_h_story_script(): basename starts with 'm' and
 * ends with ".nss", case-insensitive for ASCII letters. */
int rewrite_map_is_story_script(const char *guest_path);

/* Produce converted bytes, identity metadata and mapping rows.  On entry
 * `out` is treated as output-only and zeroed; it must not hold a live result.
 * On failure `out` is left zeroed.  Always release a successful result with
 * rewrite_map_free(). */
RewriteStatus rewrite_map_rewrite(const RewriteRequest *request, RewriteResult *out);

/* Release owned buffers and zero the struct.  Safe on zeroed/NULL input. */
void rewrite_map_free(RewriteResult *result);

/* Validate cached identity against the current original bytes, direction and
 * rule version.  Returns REWRITE_OK only on a full match; otherwise returns
 * REWRITE_ERR_RULE_VERSION (unsupported expected version),
 * REWRITE_ERR_RULE_MISMATCH, REWRITE_ERR_DIRECTION_INVALID,
 * REWRITE_ERR_DIRECTION_MISMATCH or REWRITE_ERR_SOURCE_MISMATCH.  The caller
 * must invalidate and rebuild when this returns anything other than OK. */
RewriteStatus rewrite_map_validate(const RewriteIdentity *cached,
                                   const uint8_t *source, uint32_t source_size,
                                   uint32_t direction_flag,
                                   uint32_t rewrite_rule_version);

/* Bidirectional offset lookup.  Offsets are valid in [0, original_size] and
 * [0, byte_count] respectively; the end offset maps to the other end offset.
 * REWRITE_ERR_OFFSET is returned for an out-of-range offset. */
RewriteStatus rewrite_map_orig_to_conv(const RewriteResult *result,
                                       uint32_t orig_offset,
                                       uint32_t *conv_offset);
RewriteStatus rewrite_map_conv_to_orig(const RewriteResult *result,
                                       uint32_t conv_offset,
                                       uint32_t *orig_offset);

/* Return the mapping row containing a byte offset, or NULL for the end
 * offset/out of range.  The returned pointer is owned by result. */
const RewriteSpan *rewrite_map_span_at_orig(const RewriteResult *result,
                                            uint32_t orig_offset);
const RewriteSpan *rewrite_map_span_at_conv(const RewriteResult *result,
                                            uint32_t conv_offset);

#ifdef __cplusplus
}
#endif

#endif /* REWRITE_MAP_H */
