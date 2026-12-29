#ifndef B04_T18_TELEMETRY_H
#define B04_T18_TELEMETRY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Ticket 18 / parallel task 6: lossless live telemetry snapshots.
 *
 * The live state is a read-only-at-capture, seqlock-protected counter block.
 * Capture copies a coherent immutable value snapshot and never closes, frees
 * or mutates any live object.  A snapshot can be serialized into bounded
 * line-oriented segments (each line, including '\n', is <= 112 bytes) and
 * parsed back losslessly.  Every segment carries the same snap_seq and a
 * part/total pair, so interleaved lines from different threads/snapshots can
 * be regrouped without relying on line adjacency.
 */

#define T18_TELEMETRY_ABI_VERSION 1u
#define T18_TELEMETRY_LINE_MAX    112u
/* Maximum line payload including '\n' plus one NUL terminator. */
#define T18_TELEMETRY_LINE_CAP    (T18_TELEMETRY_LINE_MAX + 1u)
#define T18_TELEMETRY_FIELD_COUNT 17u
#define T18_TELEMETRY_MAX_PARTS   T18_TELEMETRY_FIELD_COUNT

typedef enum T18TelemetryStatus {
    T18_TELEMETRY_OK = 0,
    T18_TELEMETRY_ERR_ARG,
    T18_TELEMETRY_ERR_BUSY,
    T18_TELEMETRY_ERR_CAPACITY,
    T18_TELEMETRY_ERR_SEQUENCE,
    T18_TELEMETRY_ERR_FORMAT,
    T18_TELEMETRY_ERR_FIELD,
    T18_TELEMETRY_ERR_RANGE
} T18TelemetryStatus;

typedef enum T18TelemetryField {
    T18_TELEMETRY_FIELD_MODE = 0,
    T18_TELEMETRY_FIELD_READY,
    T18_TELEMETRY_FIELD_MOUNTED,
    T18_TELEMETRY_FIELD_BOUND_OBJS,
    T18_TELEMETRY_FIELD_NATIVE_STEPS,
    T18_TELEMETRY_FIELD_REF_SCAN_SUPPORTED,
    T18_TELEMETRY_FIELD_REF_EVAL_SUPPORTED,
    T18_TELEMETRY_FIELD_REF_EVAL_UNSUPPORTED,
    T18_TELEMETRY_FIELD_ENGINE_SHOWS,
    T18_TELEMETRY_FIELD_REAL_GLYPHS,
    T18_TELEMETRY_FIELD_WAIT_HOLDS,
    T18_TELEMETRY_FIELD_PREMATURE_CONFIRMS,
    T18_TELEMETRY_FIELD_LEGAL_ADVANCES,
    T18_TELEMETRY_FIELD_FALLBACK_MISSING,
    T18_TELEMETRY_FIELD_FALLBACK_ERR,
    T18_TELEMETRY_FIELD_LAST_ERR,
    T18_TELEMETRY_FIELD_NORMAL_EXIT
} T18TelemetryField;

/* Immutable read-only snapshot value.  All fields are uint64_t so logging,
 * publishing and lossless round-trips have a single canonical width. */
typedef struct T18TelemetrySnapshot {
    uint64_t snap_seq;
    uint64_t mode;
    uint64_t ready;
    uint64_t mounted;
    uint64_t bound_objs;
    uint64_t native_steps;
    uint64_t ref_scan_supported;
    uint64_t ref_eval_supported;
    uint64_t ref_eval_unsupported;
    uint64_t engine_shows;
    uint64_t real_glyphs;
    uint64_t wait_holds;
    uint64_t premature_confirms;
    uint64_t legal_advances;
    uint64_t fallback_missing;
    uint64_t fallback_err;
    uint64_t last_err;
    uint64_t normal_exit;
} T18TelemetrySnapshot;

#if defined(_MSC_VER)
typedef volatile long long T18TelemetryAtomicU64;
#else
typedef volatile uint64_t T18TelemetryAtomicU64;
#endif

/* Live telemetry source.  Callers allocate it by value; field updates are
 * serialized by writer_lock and published through the even/odd seq seqlock.
 * Capture only performs atomic reads of seq and values (plus writer_lock is
 * never touched), so repeated snapshots leave the live object unchanged. */
typedef struct T18Telemetry {
    T18TelemetryAtomicU64 seq;
    T18TelemetryAtomicU64 writer_lock;
    T18TelemetryAtomicU64 values[T18_TELEMETRY_FIELD_COUNT];
} T18Telemetry;

/* Complete segmented log for one snapshot.  Each lines[] entry contains one
 * '\n'-terminated line whose strlen() is in [1, 112]. */
typedef struct T18TelemetryLog {
    uint32_t line_count;
    uint32_t reserved;
    char lines[T18_TELEMETRY_MAX_PARTS][T18_TELEMETRY_LINE_CAP];
} T18TelemetryLog;

const char *t18_telemetry_status_name(T18TelemetryStatus status);
const char *t18_telemetry_field_name(T18TelemetryField field);

/* Initialise or reuse a live telemetry block.  The first captured snapshot
 * has snap_seq == 1; every successful mutation publishes a new snap_seq. */
void t18_telemetry_init(T18Telemetry *live);
T18TelemetryStatus t18_telemetry_set(T18Telemetry *live,
                                     T18TelemetryField field,
                                     uint64_t value);
/* Atomic add with explicit overflow rejection.  out_value may be NULL. */
T18TelemetryStatus t18_telemetry_add(T18Telemetry *live,
                                     T18TelemetryField field,
                                     uint64_t delta,
                                     uint64_t *out_value);
/* Atomically publish all 17 fields from values (values->snap_seq is ignored;
 * the live object allocates its own monotonic snap_seq). */
T18TelemetryStatus t18_telemetry_publish(T18Telemetry *live,
                                         const T18TelemetrySnapshot *values);
/* Read a coherent immutable copy.  This function never frees or mutates live
 * and never reads writer_lock.  Returns ERR_BUSY only if no stable even seq
 * could be observed after a bounded retry budget. */
T18TelemetryStatus t18_telemetry_capture(const T18Telemetry *live,
                                         T18TelemetrySnapshot *out);

/* Format the whole snapshot into 1..17 bounded segments. */
T18TelemetryStatus t18_telemetry_format_log(const T18TelemetrySnapshot *snap,
                                            T18TelemetryLog *out);
/* Parse one complete snapshot batch.  Parts may be supplied in any order,
 * but every 1..total part must appear exactly once and all 17 fields must be
 * present exactly once. */
T18TelemetryStatus t18_telemetry_parse_log(const char *const *lines,
                                           size_t line_count,
                                           T18TelemetrySnapshot *out);
/* Select and parse only lines whose header carries snap_seq from a possibly
 * interleaved multi-snapshot/multi-thread log stream.  out_matched_lines is
 * optional and reports how many requested-seq lines were seen. */
T18TelemetryStatus t18_telemetry_parse_stream_seq(
    const char *const *lines,
    size_t line_count,
    uint64_t snap_seq,
    T18TelemetrySnapshot *out,
    size_t *out_matched_lines);

int t18_telemetry_snapshot_equal(const T18TelemetrySnapshot *a,
                                 const T18TelemetrySnapshot *b);

#ifdef __cplusplus
}
#endif

#endif /* B04_T18_TELEMETRY_H */
