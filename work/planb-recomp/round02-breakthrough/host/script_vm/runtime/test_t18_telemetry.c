#include "t18_telemetry.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

_Static_assert(sizeof(T18TelemetrySnapshot) == 18u * sizeof(uint64_t),
               "snapshot memory comparison requires no padding");
_Static_assert(T18_TELEMETRY_LINE_CAP == T18_TELEMETRY_LINE_MAX + 1u,
               "line buffer must hold max line bytes plus NUL");

static unsigned g_checks;

static void check(int cond, const char *msg)
{
    ++g_checks;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        exit(1);
    }
}

static int snapshots_equal(const T18TelemetrySnapshot *a,
                           const T18TelemetrySnapshot *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

static void snapshot_set(T18TelemetrySnapshot *s,
                         T18TelemetryField field,
                         uint64_t value)
{
    switch (field) {
    case T18_TELEMETRY_FIELD_MODE:                 s->mode = value; break;
    case T18_TELEMETRY_FIELD_READY:                s->ready = value; break;
    case T18_TELEMETRY_FIELD_MOUNTED:              s->mounted = value; break;
    case T18_TELEMETRY_FIELD_BOUND_OBJS:           s->bound_objs = value; break;
    case T18_TELEMETRY_FIELD_NATIVE_STEPS:         s->native_steps = value; break;
    case T18_TELEMETRY_FIELD_REF_SCAN_SUPPORTED:   s->ref_scan_supported = value; break;
    case T18_TELEMETRY_FIELD_REF_EVAL_SUPPORTED:   s->ref_eval_supported = value; break;
    case T18_TELEMETRY_FIELD_REF_EVAL_UNSUPPORTED: s->ref_eval_unsupported = value; break;
    case T18_TELEMETRY_FIELD_ENGINE_SHOWS:         s->engine_shows = value; break;
    case T18_TELEMETRY_FIELD_REAL_GLYPHS:          s->real_glyphs = value; break;
    case T18_TELEMETRY_FIELD_WAIT_HOLDS:           s->wait_holds = value; break;
    case T18_TELEMETRY_FIELD_PREMATURE_CONFIRMS:   s->premature_confirms = value; break;
    case T18_TELEMETRY_FIELD_LEGAL_ADVANCES:       s->legal_advances = value; break;
    case T18_TELEMETRY_FIELD_FALLBACK_MISSING:     s->fallback_missing = value; break;
    case T18_TELEMETRY_FIELD_FALLBACK_ERR:         s->fallback_err = value; break;
    case T18_TELEMETRY_FIELD_LAST_ERR:             s->last_err = value; break;
    case T18_TELEMETRY_FIELD_NORMAL_EXIT:          s->normal_exit = value; break;
    default:                                       break;
    }
}

static void fill_snapshot(T18TelemetrySnapshot *s, uint64_t seq, uint64_t base)
{
    uint32_t i;
    memset(s, 0, sizeof(*s));
    s->snap_seq = seq;
    for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
        snapshot_set(s, (T18TelemetryField)i,
                     base + (uint64_t)i * 3u + 1u);
    }
}

static int line_has_header(const char *line,
                           uint64_t seq,
                           uint32_t part,
                           uint32_t total)
{
    char prefix[160];
    int n = snprintf(prefix, sizeof(prefix),
                     "T18TEL seq=%llu part=%02u/%02u ",
                     (unsigned long long)seq,
                     (unsigned)part,
                     (unsigned)total);
    if (n <= 0 || (size_t)n >= sizeof(prefix)) return 0;
    return strncmp(line, prefix, (size_t)n) == 0;
}

static void verify_log_shape(const T18TelemetryLog *log,
                             const T18TelemetrySnapshot *snap,
                             const char *label)
{
    uint32_t i;
    size_t total_bytes = 0u;
    check(log->line_count >= 1u &&
          log->line_count <= T18_TELEMETRY_MAX_PARTS, label);
    for (i = 0u; i < log->line_count; ++i) {
        const char *line = log->lines[i];
        size_t len = strlen(line);
        check(len >= 1u && len <= T18_TELEMETRY_LINE_MAX, label);
        check(line[len - 1u] == '\n', label);
        check(strchr(line, '\r') == NULL, label);
        check(line_has_header(line, snap->snap_seq, i + 1u,
                              log->line_count), label);
        total_bytes += len;
    }
    check(total_bytes > 0u, label);
}

static void capture_equals(const T18Telemetry *live,
                           const T18TelemetrySnapshot *expected,
                           const char *label)
{
    T18TelemetrySnapshot got;
    T18TelemetryStatus st = t18_telemetry_capture(live, &got);
    check(st == T18_TELEMETRY_OK, label);
    check(snapshots_equal(&got, expected), label);
}

static void set_expected(T18Telemetry *live,
                         T18TelemetrySnapshot *expected,
                         T18TelemetryField field,
                         uint64_t value,
                         const char *label)
{
    T18TelemetryStatus st = t18_telemetry_set(live, field, value);
    check(st == T18_TELEMETRY_OK, label);
    snapshot_set(expected, field, value);
    expected->snap_seq += 1u;
    capture_equals(live, expected, label);
}

static void publish_expected(T18Telemetry *live,
                             T18TelemetrySnapshot *expected,
                             const char *label)
{
    T18TelemetryStatus st = t18_telemetry_publish(live, expected);
    check(st == T18_TELEMETRY_OK, label);
    expected->snap_seq += 1u;
    capture_equals(live, expected, label);
}

static void test_init_and_readonly_capture(void)
{
    T18Telemetry live;
    const T18Telemetry *clive = &live;
    T18TelemetrySnapshot s1;
    T18TelemetrySnapshot s2;
    T18TelemetrySnapshot zero;
    uint32_t i;

    t18_telemetry_init(&live);
    check(t18_telemetry_capture(clive, &s1) == T18_TELEMETRY_OK,
          "capture initial snapshot");
    memset(&zero, 0, sizeof(zero));
    zero.snap_seq = 1u;
    check(snapshots_equal(&s1, &zero), "initial snapshot zeroed with seq 1");
    check(t18_telemetry_capture(clive, &s2) == T18_TELEMETRY_OK,
          "capture second snapshot");
    check(snapshots_equal(&s1, &s2), "consecutive captures identical");
    check(s1.snap_seq == 1u && s2.snap_seq == 1u,
          "capture never advances live snapshot sequence");

    check(t18_telemetry_capture(NULL, &s1) == T18_TELEMETRY_ERR_ARG,
          "capture rejects null live");
    check(t18_telemetry_capture(&live, NULL) == T18_TELEMETRY_ERR_ARG,
          "capture rejects null output");
    check(t18_telemetry_snapshot_equal(NULL, &s1) == 0,
          "snapshot_equal rejects null left");
    check(t18_telemetry_snapshot_equal(&s1, NULL) == 0,
          "snapshot_equal rejects null right");
    check(t18_telemetry_snapshot_equal(&s1, &s2) == 1,
          "snapshot_equal accepts identical values");
    s2.normal_exit = 1u;
    check(t18_telemetry_snapshot_equal(&s1, &s2) == 0,
          "snapshot_equal detects changed field");

    for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
        const char *name = t18_telemetry_field_name((T18TelemetryField)i);
        check(name != NULL && strcmp(name, "invalid") != 0,
              "all field names are defined");
    }
    check(strcmp(t18_telemetry_field_name(
                     (T18TelemetryField)T18_TELEMETRY_FIELD_COUNT),
                 "invalid") == 0, "out-of-range field name");
    check(strcmp(t18_telemetry_status_name(T18_TELEMETRY_OK), "ok") == 0,
          "status ok name");
    check(strcmp(t18_telemetry_status_name(T18_TELEMETRY_ERR_RANGE),
                 "err_range") == 0, "status range name");
    check(strcmp(t18_telemetry_status_name((T18TelemetryStatus)99),
                 "invalid") == 0, "unknown status name");
}

static void test_updates_and_publish(void)
{
    static const uint64_t initial_values[T18_TELEMETRY_FIELD_COUNT] = {
        2u, 1u, 1u, 4u, 10u, 1u, 1u, 2u, 5u,
        17u, 3u, 0u, 4u, 1u, 2u, 37u, 0u
    };
    T18Telemetry live;
    T18TelemetrySnapshot expected;
    T18TelemetrySnapshot got;
    T18TelemetrySnapshot batch;
    uint32_t i;

    t18_telemetry_init(&live);
    memset(&expected, 0, sizeof(expected));
    expected.snap_seq = 1u;

    for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
        T18TelemetryStatus st = t18_telemetry_set(
            &live, (T18TelemetryField)i, initial_values[i]);
        check(st == T18_TELEMETRY_OK, "set each field succeeds");
        expected.snap_seq += 1u;
        snapshot_set(&expected, (T18TelemetryField)i, initial_values[i]);
        capture_equals(&live, &expected, "set field captured exactly");
    }

    {
        uint64_t out_value = 0u;
        T18TelemetryStatus st = t18_telemetry_add(
            &live, T18_TELEMETRY_FIELD_NATIVE_STEPS, 5u, &out_value);
        check(st == T18_TELEMETRY_OK, "add with output succeeds");
        check(out_value == expected.native_steps + 5u,
              "add reports new value");
        expected.native_steps += 5u;
        expected.snap_seq += 1u;
        capture_equals(&live, &expected, "add captured exactly");
    }
    {
        T18TelemetryStatus st = t18_telemetry_add(
            &live, T18_TELEMETRY_FIELD_ENGINE_SHOWS, 3u, NULL);
        check(st == T18_TELEMETRY_OK, "add with null output succeeds");
        expected.engine_shows += 3u;
        expected.snap_seq += 1u;
        capture_equals(&live, &expected, "add null output captured");
    }

    check(t18_telemetry_set(&live,
                            (T18TelemetryField)T18_TELEMETRY_FIELD_COUNT,
                            9u) ==
              T18_TELEMETRY_ERR_ARG, "set rejects invalid field");
    check(t18_telemetry_add(&live, (T18TelemetryField)99, 1u, NULL) ==
              T18_TELEMETRY_ERR_ARG, "add rejects invalid field");
    check(t18_telemetry_set(NULL, T18_TELEMETRY_FIELD_MODE, 1u) ==
              T18_TELEMETRY_ERR_ARG, "set rejects null live");
    check(t18_telemetry_add(NULL, T18_TELEMETRY_FIELD_MODE, 1u, NULL) ==
              T18_TELEMETRY_ERR_ARG, "add rejects null live");
    capture_equals(&live, &expected, "failed mutations leave live intact");

    {
        T18Telemetry overflow;
        T18TelemetrySnapshot osnap;
        uint64_t out_value = 123u;
        t18_telemetry_init(&overflow);
        check(t18_telemetry_set(&overflow, T18_TELEMETRY_FIELD_MODE,
                                UINT64_MAX) == T18_TELEMETRY_OK,
              "set UINT64_MAX");
        check(t18_telemetry_add(&overflow, T18_TELEMETRY_FIELD_MODE,
                                1u, &out_value) == T18_TELEMETRY_ERR_RANGE,
              "add rejects overflow");
        check(out_value == 123u, "overflow leaves output untouched");
        check(t18_telemetry_capture(&overflow, &osnap) == T18_TELEMETRY_OK,
              "capture after overflow");
        check(osnap.snap_seq == 2u && osnap.mode == UINT64_MAX,
              "overflow did not mutate value or sequence");
    }

    fill_snapshot(&batch, 777777u, 50u);
    {
        uint64_t next_seq = expected.snap_seq + 1u;
        T18TelemetryStatus st = t18_telemetry_publish(&live, &batch);
        check(st == T18_TELEMETRY_OK, "bulk publish succeeds");
        expected = batch;
        expected.snap_seq = next_seq;
        capture_equals(&live, &expected,
                       "bulk publish ignores source snap_seq");
    }
    check(t18_telemetry_publish(NULL, &batch) == T18_TELEMETRY_ERR_ARG,
          "publish rejects null live");
    check(t18_telemetry_publish(&live, NULL) == T18_TELEMETRY_ERR_ARG,
          "publish rejects null values");
    check(t18_telemetry_capture(&live, &got) == T18_TELEMETRY_OK &&
          snapshots_equal(&got, &expected),
          "failed publish leaves live intact");
}

static void test_live_progress_and_normal_exit(void)
{
    T18Telemetry live;
    T18TelemetrySnapshot cur;
    uint64_t i;

    t18_telemetry_init(&live);
    memset(&cur, 0, sizeof(cur));
    cur.snap_seq = 1u;
    cur.mode = 2u;
    cur.ready = 0u;
    cur.mounted = 0u;
    cur.bound_objs = 0u;
    publish_expected(&live, &cur, "lifecycle start publish");

    cur.mounted = 1u;
    cur.bound_objs = 2u;
    cur.ready = 1u;
    publish_expected(&live, &cur, "lifecycle mount publish");

    for (i = 1u; i <= 64u; ++i) {
        if ((i & 1u) == 0u) {
            cur.native_steps += 1u;
            if (i % 3u == 0u) cur.engine_shows += 1u;
            cur.real_glyphs += 2u;
            if (i % 10u == 0u) cur.legal_advances += 1u;
            if (i == 8u) cur.premature_confirms += 1u;
            if (i == 12u) {
                cur.ref_scan_supported = 1u;
                cur.ref_eval_supported = 1u;
                cur.ref_eval_unsupported = 3u;
            }
            if (i == 24u) {
                cur.fallback_missing = 1u;
                cur.fallback_err = 2u;
                cur.last_err = 37u;
            }
            publish_expected(&live, &cur, "lifecycle even publish");
        } else {
            set_expected(&live, &cur, T18_TELEMETRY_FIELD_NATIVE_STEPS,
                         cur.native_steps + 1u, "lifecycle odd step");
            if (i % 3u == 0u) {
                set_expected(&live, &cur, T18_TELEMETRY_FIELD_ENGINE_SHOWS,
                             cur.engine_shows + 1u,
                             "lifecycle odd engine show");
            }
            if (i == 5u) {
                set_expected(&live, &cur, T18_TELEMETRY_FIELD_WAIT_HOLDS,
                             1u, "lifecycle odd wait hold");
            }
            if (i == 7u) {
                set_expected(&live, &cur,
                             T18_TELEMETRY_FIELD_PREMATURE_CONFIRMS,
                             1u, "lifecycle odd premature confirm");
            }
        }
        {
            T18TelemetrySnapshot repeated;
            unsigned k;
            for (k = 0u; k < 4u; ++k) {
                check(t18_telemetry_capture(&live, &repeated) ==
                          T18_TELEMETRY_OK,
                      "repeated live capture succeeds");
                check(snapshots_equal(&repeated, &cur),
                      "repeated live capture does not disturb live object");
            }
        }
    }

    check(cur.native_steps == 64u, "lifecycle 64 native steps");
    check(cur.engine_shows == 21u, "lifecycle 21 engine shows");
    check(cur.real_glyphs == 64u, "lifecycle 64 real glyphs");
    check(cur.wait_holds == 1u, "lifecycle wait hold preserved");
    check(cur.premature_confirms == 2u,
          "lifecycle premature confirm counter");
    check(cur.legal_advances == 6u, "lifecycle legal advances");
    check(cur.ref_scan_supported == 1u &&
          cur.ref_eval_supported == 1u &&
          cur.ref_eval_unsupported == 3u,
          "lifecycle reference support counters");
    check(cur.fallback_missing == 1u && cur.fallback_err == 2u &&
          cur.last_err == 37u, "lifecycle fallback/error counters");
    check(cur.normal_exit == 0u, "lifecycle not exited before finish");

    set_expected(&live, &cur, T18_TELEMETRY_FIELD_NORMAL_EXIT, 1u,
                 "lifecycle normal exit publish");
    check(cur.normal_exit == 1u && cur.native_steps == 64u &&
          cur.engine_shows == 21u && cur.real_glyphs == 64u,
          "normal exit preserves all live progress counters");
    {
        uint64_t exit_seq = cur.snap_seq;
        T18TelemetrySnapshot after;
        unsigned k;
        for (k = 0u; k < 8u; ++k) {
            check(t18_telemetry_capture(&live, &after) == T18_TELEMETRY_OK,
                  "post-exit snapshot succeeds");
            check(snapshots_equal(&after, &cur),
                  "post-exit snapshot retains normal_exit and counters");
            check(after.snap_seq == exit_seq,
                  "post-exit capture is read-only");
        }
    }
}

static void test_log_format_and_roundtrip(void)
{
    T18TelemetrySnapshot max_snap;
    T18TelemetrySnapshot small_snap;
    T18TelemetryLog log;
    T18TelemetrySnapshot parsed;
    const char *ptrs[T18_TELEMETRY_MAX_PARTS];
    const char *rev[T18_TELEMETRY_MAX_PARTS];
    uint32_t i;
    size_t total_bytes = 0u;

    memset(&max_snap, 0, sizeof(max_snap));
    max_snap.snap_seq = UINT64_MAX;
    for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
        snapshot_set(&max_snap, (T18TelemetryField)i, UINT64_MAX);
    }
    check(t18_telemetry_format_log(&max_snap, &log) == T18_TELEMETRY_OK,
          "format max snapshot");
    verify_log_shape(&log, &max_snap, "max log shape");
    check(log.line_count > 1u,
          "max snapshot is segmented into multiple <=112-byte lines");
    for (i = 0u; i < log.line_count; ++i) {
        total_bytes += strlen(log.lines[i]);
        ptrs[i] = log.lines[i];
        rev[log.line_count - 1u - i] = log.lines[i];
    }
    check(total_bytes > T18_TELEMETRY_LINE_MAX,
          "aggregate max log exceeds single-line 112-byte limit");
    check(t18_telemetry_parse_log(ptrs, log.line_count, &parsed) ==
              T18_TELEMETRY_OK, "parse max segmented log");
    check(snapshots_equal(&parsed, &max_snap),
          "max snapshot round-trips losslessly");
    check(t18_telemetry_parse_log(rev, log.line_count, &parsed) ==
              T18_TELEMETRY_OK, "parse reversed part order");
    check(snapshots_equal(&parsed, &max_snap),
          "reversed part order round-trips identically");

    fill_snapshot(&small_snap, 42u, 10u);
    check(t18_telemetry_format_log(&small_snap, &log) == T18_TELEMETRY_OK,
          "format small snapshot");
    verify_log_shape(&log, &small_snap, "small log shape");
    for (i = 0u; i < log.line_count; ++i) ptrs[i] = log.lines[i];
    check(t18_telemetry_parse_log(ptrs, log.line_count, &parsed) ==
              T18_TELEMETRY_OK, "parse small segmented log");
    check(snapshots_equal(&parsed, &small_snap),
          "small snapshot round-trips losslessly");

    check(t18_telemetry_format_log(NULL, &log) == T18_TELEMETRY_ERR_ARG,
          "format rejects null snapshot");
    check(t18_telemetry_format_log(&small_snap, NULL) ==
              T18_TELEMETRY_ERR_ARG, "format rejects null output");
    check(t18_telemetry_parse_log(NULL, 1u, &parsed) ==
              T18_TELEMETRY_ERR_ARG, "parse rejects null lines");
    check(t18_telemetry_parse_log(ptrs, log.line_count, NULL) ==
              T18_TELEMETRY_ERR_ARG, "parse rejects null output");
    check(t18_telemetry_parse_log(ptrs, 0u, &parsed) ==
              T18_TELEMETRY_ERR_SEQUENCE, "parse rejects empty log");
}

static int find_line_with(const T18TelemetryLog *log, const char *needle)
{
    uint32_t i;
    for (i = 0u; i < log->line_count; ++i) {
        if (strstr(log->lines[i], needle) != NULL) return (int)i;
    }
    return -1;
}

static void test_parse_rejections(void)
{
    T18TelemetrySnapshot base_snap;
    T18TelemetrySnapshot parsed;
    T18TelemetryLog log;
    const char *ptrs[T18_TELEMETRY_MAX_PARTS];
    char buf[T18_TELEMETRY_LINE_CAP];
    char over[T18_TELEMETRY_LINE_MAX + 8u];
    int idx;
    uint32_t i;
    size_t len;

    memset(&base_snap, 0, sizeof(base_snap));
    base_snap.snap_seq = 1u;
    check(t18_telemetry_format_log(&base_snap, &log) == T18_TELEMETRY_OK,
          "base snapshot formats for rejection tests");
    check(log.line_count >= 2u, "base snapshot has multiple lines");
    for (i = 0u; i < log.line_count; ++i) ptrs[i] = log.lines[i];

    memset(over, 'A', sizeof(over));
    over[T18_TELEMETRY_LINE_MAX] = 'B';
    over[T18_TELEMETRY_LINE_MAX + 1u] = '\0';
    {
        const char *one[1];
        one[0] = over;
        check(t18_telemetry_parse_log(one, 1u, &parsed) ==
                  T18_TELEMETRY_ERR_RANGE,
              "reject line longer than 112 bytes");
    }
    {
        const char *bad_fmt[] = { "T18TEL nope\n" };
        const char *empty[] = { "" };
        const char *bad_part[] = { "T18TEL seq=1 part=04/03 mode=0\n" };
        const char *overflow[] = {
            "T18TEL seq=18446744073709551616 part=01/01 mode=0\n"
        };
        const char *bad_value[] = { "T18TEL seq=1 part=01/01 mode=x\n" };
        const char *trailing[] = { "T18TEL seq=1 part=01/01 mode=0 \n" };
        check(t18_telemetry_parse_log(bad_fmt, 1u, &parsed) ==
                  T18_TELEMETRY_ERR_FORMAT, "reject malformed header");
        check(t18_telemetry_parse_log(empty, 1u, &parsed) ==
                  T18_TELEMETRY_ERR_FORMAT, "reject empty line");
        check(t18_telemetry_parse_log(bad_part, 1u, &parsed) ==
                  T18_TELEMETRY_ERR_SEQUENCE, "reject part > total");
        check(t18_telemetry_parse_log(overflow, 1u, &parsed) ==
                  T18_TELEMETRY_ERR_RANGE, "reject uint64 overflow");
        check(t18_telemetry_parse_log(bad_value, 1u, &parsed) ==
                  T18_TELEMETRY_ERR_FORMAT, "reject non-decimal field");
        check(t18_telemetry_parse_log(trailing, 1u, &parsed) ==
                  T18_TELEMETRY_ERR_FORMAT, "reject trailing space");
    }

    idx = find_line_with(&log, "mode=");
    check(idx >= 0, "find line containing mode");
    if (idx >= 0) {
        char *hit;
        memcpy(buf, log.lines[idx], strlen(log.lines[idx]) + 1u);
        hit = strstr(buf, "mode=");
        check(hit != NULL, "find mode token");
        if (hit) {
            hit[0] = 'x';
            ptrs[idx] = buf;
            check(t18_telemetry_parse_log(ptrs, log.line_count, &parsed) ==
                      T18_TELEMETRY_ERR_FIELD, "reject unknown field");
            ptrs[idx] = log.lines[idx];
        }
    }

    idx = find_line_with(&log, "ready=");
    check(idx >= 0, "find line containing ready");
    if (idx >= 0) {
        char *hit;
        memcpy(buf, log.lines[idx], strlen(log.lines[idx]) + 1u);
        hit = strstr(buf, "ready=0");
        check(hit != NULL, "find ready=0 token");
        if (hit) {
            memcpy(hit, "mode=00", 7u);
            ptrs[idx] = buf;
            check(t18_telemetry_parse_log(ptrs, log.line_count, &parsed) ==
                      T18_TELEMETRY_ERR_FIELD, "reject duplicate field");
            ptrs[idx] = log.lines[idx];
        }
    }

    idx = find_line_with(&log, "mode=0 ");
    check(idx >= 0, "find line containing mode token with separator");
    if (idx >= 0) {
        char *hit;
        memcpy(buf, log.lines[idx], strlen(log.lines[idx]) + 1u);
        hit = strstr(buf, "mode=0 ");
        check(hit != NULL, "find removable mode token");
        if (hit) {
            memmove(hit, hit + 7u, strlen(hit + 7u) + 1u);
            ptrs[idx] = buf;
            check(t18_telemetry_parse_log(ptrs, log.line_count, &parsed) ==
                      T18_TELEMETRY_ERR_FIELD,
                  "reject missing mode field");
            ptrs[idx] = log.lines[idx];
        }
    }

    memcpy(buf, log.lines[1], strlen(log.lines[1]) + 1u);
    {
        char *hit = strstr(buf, "seq=1");
        check(hit != NULL, "find second-line seq");
        if (hit) {
            hit[4] = '2';
            ptrs[1] = buf;
            check(t18_telemetry_parse_log(ptrs, log.line_count, &parsed) ==
                      T18_TELEMETRY_ERR_SEQUENCE, "reject mismatched seq");
        }
    }
    for (i = 0u; i < log.line_count; ++i) ptrs[i] = log.lines[i];

    {
        const char *dup_part[T18_TELEMETRY_MAX_PARTS];
        dup_part[0] = log.lines[0];
        dup_part[1] = log.lines[0];
        dup_part[2] = log.lines[2];
        check(t18_telemetry_parse_log(dup_part, log.line_count, &parsed) ==
                  T18_TELEMETRY_ERR_SEQUENCE, "reject duplicate part");
    }
    check(t18_telemetry_parse_log(ptrs, 2u, &parsed) ==
              T18_TELEMETRY_ERR_SEQUENCE, "reject missing parts");
    check(t18_telemetry_parse_log(ptrs, 1u, &parsed) ==
              T18_TELEMETRY_ERR_SEQUENCE, "reject too few lines");
    len = strlen(log.lines[0]);
    check(len <= T18_TELEMETRY_LINE_MAX, "rejection source line bounded");
}

static void test_interleaved_streams(void)
{
    T18TelemetrySnapshot snaps[3];
    T18TelemetryLog logs[3];
    T18TelemetrySnapshot parsed;
    const char *stream[3u * T18_TELEMETRY_MAX_PARTS];
    size_t stream_count = 0u;
    uint32_t round;
    uint32_t k;
    uint32_t max_lines = 0u;

    for (k = 0u; k < 3u; ++k) {
        fill_snapshot(&snaps[k], 1000u * (uint64_t)(k + 1u) + 7u,
                      10u + (uint64_t)k * 29u);
        check(t18_telemetry_format_log(&snaps[k], &logs[k]) ==
                  T18_TELEMETRY_OK, "format interleaved source snapshot");
        verify_log_shape(&logs[k], &snaps[k], "interleaved log shape");
        if (logs[k].line_count > max_lines) {
            max_lines = logs[k].line_count;
        }
    }
    for (round = 0u; round < max_lines; ++round) {
        for (k = 0u; k < 3u; ++k) {
            if (round < logs[k].line_count) {
                stream[stream_count++] = logs[k].lines[round];
            }
        }
    }

    for (k = 0u; k < 3u; ++k) {
        size_t matched = 0u;
        check(t18_telemetry_parse_stream_seq(
                  stream, stream_count, snaps[k].snap_seq,
                  &parsed, &matched) == T18_TELEMETRY_OK,
              "parse selected interleaved seq");
        check(snapshots_equal(&parsed, &snaps[k]),
              "interleaved snapshot round-trips exactly");
        check(matched == (size_t)logs[k].line_count,
              "selected parser reports matched segments");
    }
    {
        size_t matched = 123u;
        check(t18_telemetry_parse_stream_seq(
                  stream, stream_count, 999999u, &parsed, &matched) ==
                  T18_TELEMETRY_ERR_SEQUENCE,
              "missing selected seq rejected");
        check(matched == 0u, "missing selected seq matches zero lines");
    }
    check(t18_telemetry_parse_stream_seq(
              NULL, 1u, snaps[0].snap_seq, &parsed, NULL) ==
              T18_TELEMETRY_ERR_ARG, "stream parser rejects null lines");
    check(t18_telemetry_parse_stream_seq(
              stream, stream_count, snaps[0].snap_seq, NULL, NULL) ==
              T18_TELEMETRY_ERR_ARG, "stream parser rejects null output");
}

#if defined(_WIN32)
typedef struct T18ThreadCtx {
    T18Telemetry *live;
    unsigned iterations;
    int writer;
    unsigned checks;
    unsigned fails;
} T18ThreadCtx;

static int thread_check(T18ThreadCtx *ctx, int cond)
{
    ++ctx->checks;
    if (!cond) ++ctx->fails;
    return cond;
}

static DWORD WINAPI writer_thread(LPVOID arg)
{
    T18ThreadCtx *ctx = (T18ThreadCtx *)arg;
    unsigned i;
    for (i = 1u; i <= ctx->iterations; ++i) {
        T18TelemetrySnapshot s;
        uint64_t step = (uint64_t)i;
        T18TelemetryStatus st;
        memset(&s, 0, sizeof(s));
        s.mode = 2u;
        s.ready = 1u;
        s.mounted = 1u;
        s.bound_objs = 3u;
        s.native_steps = step;
        s.ref_scan_supported = 1u;
        s.ref_eval_supported = 1u;
        s.ref_eval_unsupported = step % 5u;
        s.engine_shows = step * 3u;
        s.real_glyphs = step * 7u;
        s.wait_holds = step / 10u;
        s.premature_confirms = step / 100u;
        s.legal_advances = step / 10u;
        s.fallback_missing = step % 3u;
        s.fallback_err = step % 4u;
        s.last_err = step % 7u;
        s.normal_exit = 0u;
        st = t18_telemetry_publish(ctx->live, &s);
        if (!thread_check(ctx, st == T18_TELEMETRY_OK)) return 0u;
    }
    return 0u;
}

static DWORD WINAPI reader_thread(LPVOID arg)
{
    T18ThreadCtx *ctx = (T18ThreadCtx *)arg;
    unsigned i;
    uint64_t prev_seq = 0u;
    for (i = 0u; i < ctx->iterations; ++i) {
        T18TelemetrySnapshot s;
        T18TelemetrySnapshot parsed;
        T18TelemetryStatus st = T18_TELEMETRY_ERR_BUSY;
        unsigned tries;
        T18TelemetryLog log;
        const char *ptrs[T18_TELEMETRY_MAX_PARTS];
        uint32_t j;
        for (tries = 0u; tries < 16u; ++tries) {
            st = t18_telemetry_capture(ctx->live, &s);
            if (st != T18_TELEMETRY_ERR_BUSY) break;
        }
        if (!thread_check(ctx, st == T18_TELEMETRY_OK)) return 0u;
        if (!thread_check(ctx,
                          s.mode == 2u && s.ready == 1u &&
                          s.mounted == 1u && s.bound_objs == 3u &&
                          s.ref_scan_supported == 1u &&
                          s.ref_eval_supported == 1u &&
                          s.normal_exit == 0u)) return 0u;
        if (!thread_check(ctx,
                          s.engine_shows == s.native_steps * 3u &&
                          s.real_glyphs == s.native_steps * 7u))
            return 0u;
        if (!thread_check(ctx,
                          s.wait_holds == s.native_steps / 10u &&
                          s.legal_advances == s.native_steps / 10u &&
                          s.premature_confirms == s.native_steps / 100u))
            return 0u;
        if (!thread_check(ctx,
                          s.ref_eval_unsupported == s.native_steps % 5u &&
                          s.fallback_missing == s.native_steps % 3u &&
                          s.fallback_err == s.native_steps % 4u &&
                          s.last_err == s.native_steps % 7u))
            return 0u;
        if (!thread_check(ctx, s.snap_seq >= prev_seq)) return 0u;
        prev_seq = s.snap_seq;

        st = t18_telemetry_format_log(&s, &log);
        if (!thread_check(ctx, st == T18_TELEMETRY_OK &&
                               log.line_count >= 1u &&
                               log.line_count <= T18_TELEMETRY_MAX_PARTS))
            return 0u;
        for (j = 0u; j < log.line_count; ++j) {
            size_t len = strlen(log.lines[j]);
            if (!thread_check(ctx,
                              len >= 1u &&
                              len <= T18_TELEMETRY_LINE_MAX &&
                              log.lines[j][len - 1u] == '\n'))
                return 0u;
            ptrs[j] = log.lines[j];
        }
        st = t18_telemetry_parse_log(ptrs, log.line_count, &parsed);
        if (!thread_check(ctx, st == T18_TELEMETRY_OK &&
                               snapshots_equal(&parsed, &s)))
            return 0u;
    }
    return 0u;
}

static void test_concurrent_capture_format_parse(void)
{
    T18Telemetry live;
    T18TelemetrySnapshot base;
    T18TelemetrySnapshot fin;
    T18ThreadCtx wctx;
    T18ThreadCtx r1ctx;
    T18ThreadCtx r2ctx;
    HANDLE threads[3];
    DWORD tid = 0u;
    unsigned i;

    t18_telemetry_init(&live);
    memset(&base, 0, sizeof(base));
    base.mode = 2u;
    base.ready = 1u;
    base.mounted = 1u;
    base.bound_objs = 3u;
    base.ref_scan_supported = 1u;
    base.ref_eval_supported = 1u;
    check(t18_telemetry_publish(&live, &base) == T18_TELEMETRY_OK,
          "concurrent base publish");

    memset(&wctx, 0, sizeof(wctx));
    memset(&r1ctx, 0, sizeof(r1ctx));
    memset(&r2ctx, 0, sizeof(r2ctx));
    wctx.live = &live;
    wctx.iterations = 50000u;
    wctx.writer = 1;
    r1ctx.live = &live;
    r1ctx.iterations = 6000u;
    r2ctx.live = &live;
    r2ctx.iterations = 6000u;

    threads[0] = CreateThread(NULL, 0u, writer_thread, &wctx, 0u, &tid);
    check(threads[0] != NULL, "create writer thread");
    threads[1] = CreateThread(NULL, 0u, reader_thread, &r1ctx, 0u, &tid);
    check(threads[1] != NULL, "create reader thread 1");
    threads[2] = CreateThread(NULL, 0u, reader_thread, &r2ctx, 0u, &tid);
    check(threads[2] != NULL, "create reader thread 2");

    for (i = 0u; i < 3u; ++i) {
        DWORD wr = WaitForSingleObject(threads[i], 60000u);
        check(wr == WAIT_OBJECT_0, "join telemetry worker thread");
        (void)CloseHandle(threads[i]);
    }
    check(wctx.fails == 0u, "writer thread all checks passed");
    check(r1ctx.fails == 0u, "reader thread 1 all checks passed");
    check(r2ctx.fails == 0u, "reader thread 2 all checks passed");
    g_checks += wctx.checks + r1ctx.checks + r2ctx.checks;

    check(t18_telemetry_capture(&live, &fin) == T18_TELEMETRY_OK,
          "final concurrent capture");
    check(fin.native_steps == 50000u, "concurrent writer final steps");
    check(fin.engine_shows == 150000u && fin.real_glyphs == 350000u,
          "concurrent derived counters coherent");
    check(fin.wait_holds == 5000u && fin.legal_advances == 5000u &&
          fin.premature_confirms == 500u &&
          fin.ref_eval_unsupported == 0u &&
          fin.fallback_missing == 2u && fin.fallback_err == 0u &&
          fin.last_err == 6u, "concurrent all fields coherent");
    set_expected(&live, &fin, T18_TELEMETRY_FIELD_NORMAL_EXIT, 1u,
                 "concurrent normal exit");
    check(fin.native_steps == 50000u && fin.normal_exit == 1u,
          "concurrent normal exit preserves live counters");
}
#endif

int main(void)
{
    test_init_and_readonly_capture();
    test_updates_and_publish();
    test_live_progress_and_normal_exit();
    test_log_format_and_roundtrip();
    test_parse_rejections();
    test_interleaved_streams();
#if defined(_WIN32)
    test_concurrent_capture_format_parse();
#endif
    printf("T18_TELEMETRY_TEST PASS checks=%u\n", g_checks);
    return 0;
}
