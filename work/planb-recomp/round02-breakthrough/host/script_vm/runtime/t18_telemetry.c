#include "t18_telemetry.h"

#include <string.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define T18_STATIC_ASSERT(cond, id) _Static_assert((cond), #id)
#else
#define T18_STATIC_ASSERT(cond, id) typedef char t18_sa_##id[(cond) ? 1 : -1]
#endif

T18_STATIC_ASSERT(sizeof(T18TelemetryAtomicU64) == 8u, atomic64_size);
T18_STATIC_ASSERT(sizeof(T18TelemetrySnapshot) == 18u * sizeof(uint64_t), snapshot_size);
T18_STATIC_ASSERT(T18_TELEMETRY_MAX_PARTS < 100u, max_parts_two_digit);
T18_STATIC_ASSERT(T18_TELEMETRY_MAX_PARTS <= 32u, max_parts_bitmap);

typedef struct T18FieldDesc {
    const char *name;
    size_t len;
    T18TelemetryField field;
} T18FieldDesc;

static const T18FieldDesc g_t18_fields[T18_TELEMETRY_FIELD_COUNT] = {
    { "mode",                  sizeof("mode") - 1u,                  T18_TELEMETRY_FIELD_MODE },
    { "ready",                 sizeof("ready") - 1u,                 T18_TELEMETRY_FIELD_READY },
    { "mounted",               sizeof("mounted") - 1u,               T18_TELEMETRY_FIELD_MOUNTED },
    { "bound_objs",            sizeof("bound_objs") - 1u,            T18_TELEMETRY_FIELD_BOUND_OBJS },
    { "native_steps",          sizeof("native_steps") - 1u,          T18_TELEMETRY_FIELD_NATIVE_STEPS },
    { "ref_scan_supported",    sizeof("ref_scan_supported") - 1u,    T18_TELEMETRY_FIELD_REF_SCAN_SUPPORTED },
    { "ref_eval_supported",    sizeof("ref_eval_supported") - 1u,    T18_TELEMETRY_FIELD_REF_EVAL_SUPPORTED },
    { "ref_eval_unsupported",  sizeof("ref_eval_unsupported") - 1u,  T18_TELEMETRY_FIELD_REF_EVAL_UNSUPPORTED },
    { "engine_shows",          sizeof("engine_shows") - 1u,          T18_TELEMETRY_FIELD_ENGINE_SHOWS },
    { "real_glyphs",           sizeof("real_glyphs") - 1u,           T18_TELEMETRY_FIELD_REAL_GLYPHS },
    { "wait_holds",            sizeof("wait_holds") - 1u,            T18_TELEMETRY_FIELD_WAIT_HOLDS },
    { "premature_confirms",    sizeof("premature_confirms") - 1u,    T18_TELEMETRY_FIELD_PREMATURE_CONFIRMS },
    { "legal_advances",        sizeof("legal_advances") - 1u,        T18_TELEMETRY_FIELD_LEGAL_ADVANCES },
    { "fallback_missing",      sizeof("fallback_missing") - 1u,      T18_TELEMETRY_FIELD_FALLBACK_MISSING },
    { "fallback_err",          sizeof("fallback_err") - 1u,          T18_TELEMETRY_FIELD_FALLBACK_ERR },
    { "last_err",              sizeof("last_err") - 1u,              T18_TELEMETRY_FIELD_LAST_ERR },
    { "normal_exit",           sizeof("normal_exit") - 1u,           T18_TELEMETRY_FIELD_NORMAL_EXIT }
};

T18_STATIC_ASSERT(sizeof(g_t18_fields) / sizeof(g_t18_fields[0]) ==
                      T18_TELEMETRY_FIELD_COUNT,
                  field_desc_count);

static uint64_t t18_atomic_load64(const T18TelemetryAtomicU64 *p)
{
#if defined(_MSC_VER)
    return (uint64_t)_InterlockedCompareExchange64(
        (volatile long long *)(void *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

static void t18_atomic_store64(T18TelemetryAtomicU64 *p, uint64_t value)
{
#if defined(_MSC_VER)
    (void)_InterlockedExchange64(p, (long long)value);
#else
    __atomic_store_n(p, value, __ATOMIC_RELEASE);
#endif
}

static int t18_atomic_cas64(T18TelemetryAtomicU64 *p,
                            uint64_t *expected,
                            uint64_t desired)
{
#if defined(_MSC_VER)
    long long prev = _InterlockedCompareExchange64(
        p, (long long)desired, (long long)*expected);
    if ((uint64_t)prev == *expected) return 1;
    *expected = (uint64_t)prev;
    return 0;
#else
    return __atomic_compare_exchange_n(
        p, expected, desired, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ? 1 : 0;
#endif
}

static void t18_writer_acquire(T18Telemetry *live)
{
    for (;;) {
        uint64_t expected = 0u;
        if (t18_atomic_cas64(&live->writer_lock, &expected, 1u)) return;
    }
}

static void t18_writer_release(T18Telemetry *live)
{
    t18_atomic_store64(&live->writer_lock, 0u);
}

static void t18_writer_mark_begin(T18Telemetry *live)
{
    uint64_t seq = t18_atomic_load64(&live->seq);
    t18_atomic_store64(&live->seq, seq + 1u);
}

static void t18_writer_commit(T18Telemetry *live)
{
    uint64_t seq = t18_atomic_load64(&live->seq);
    t18_atomic_store64(&live->seq, seq + 1u);
    t18_writer_release(live);
}

static uint64_t t18_snapshot_get(const T18TelemetrySnapshot *s,
                                 T18TelemetryField field)
{
    switch (field) {
    case T18_TELEMETRY_FIELD_MODE:                 return s->mode;
    case T18_TELEMETRY_FIELD_READY:                return s->ready;
    case T18_TELEMETRY_FIELD_MOUNTED:              return s->mounted;
    case T18_TELEMETRY_FIELD_BOUND_OBJS:           return s->bound_objs;
    case T18_TELEMETRY_FIELD_NATIVE_STEPS:         return s->native_steps;
    case T18_TELEMETRY_FIELD_REF_SCAN_SUPPORTED:   return s->ref_scan_supported;
    case T18_TELEMETRY_FIELD_REF_EVAL_SUPPORTED:   return s->ref_eval_supported;
    case T18_TELEMETRY_FIELD_REF_EVAL_UNSUPPORTED: return s->ref_eval_unsupported;
    case T18_TELEMETRY_FIELD_ENGINE_SHOWS:         return s->engine_shows;
    case T18_TELEMETRY_FIELD_REAL_GLYPHS:          return s->real_glyphs;
    case T18_TELEMETRY_FIELD_WAIT_HOLDS:           return s->wait_holds;
    case T18_TELEMETRY_FIELD_PREMATURE_CONFIRMS:   return s->premature_confirms;
    case T18_TELEMETRY_FIELD_LEGAL_ADVANCES:       return s->legal_advances;
    case T18_TELEMETRY_FIELD_FALLBACK_MISSING:     return s->fallback_missing;
    case T18_TELEMETRY_FIELD_FALLBACK_ERR:         return s->fallback_err;
    case T18_TELEMETRY_FIELD_LAST_ERR:             return s->last_err;
    case T18_TELEMETRY_FIELD_NORMAL_EXIT:          return s->normal_exit;
    default:                                       return 0u;
    }
}

static void t18_snapshot_set(T18TelemetrySnapshot *s,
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

static int t18_valid_field(T18TelemetryField field)
{
    return (int)field >= 0 && (uint32_t)field < T18_TELEMETRY_FIELD_COUNT;
}

const char *t18_telemetry_status_name(T18TelemetryStatus status)
{
    switch (status) {
    case T18_TELEMETRY_OK:            return "ok";
    case T18_TELEMETRY_ERR_ARG:       return "err_arg";
    case T18_TELEMETRY_ERR_BUSY:      return "err_busy";
    case T18_TELEMETRY_ERR_CAPACITY:  return "err_capacity";
    case T18_TELEMETRY_ERR_SEQUENCE:  return "err_sequence";
    case T18_TELEMETRY_ERR_FORMAT:    return "err_format";
    case T18_TELEMETRY_ERR_FIELD:     return "err_field";
    case T18_TELEMETRY_ERR_RANGE:     return "err_range";
    default:                          return "invalid";
    }
}

const char *t18_telemetry_field_name(T18TelemetryField field)
{
    if (!t18_valid_field(field)) return "invalid";
    return g_t18_fields[(uint32_t)field].name;
}

void t18_telemetry_init(T18Telemetry *live)
{
    uint32_t i;
    if (!live) return;
    t18_atomic_store64(&live->seq, 0u);
    t18_atomic_store64(&live->writer_lock, 0u);
    for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
        t18_atomic_store64(&live->values[i], 0u);
    }
}

T18TelemetryStatus t18_telemetry_set(T18Telemetry *live,
                                     T18TelemetryField field,
                                     uint64_t value)
{
    if (!live || !t18_valid_field(field)) return T18_TELEMETRY_ERR_ARG;
    t18_writer_acquire(live);
    t18_writer_mark_begin(live);
    t18_atomic_store64(&live->values[(uint32_t)field], value);
    t18_writer_commit(live);
    return T18_TELEMETRY_OK;
}

T18TelemetryStatus t18_telemetry_add(T18Telemetry *live,
                                     T18TelemetryField field,
                                     uint64_t delta,
                                     uint64_t *out_value)
{
    uint64_t current;
    uint64_t next;
    if (!live || !t18_valid_field(field)) return T18_TELEMETRY_ERR_ARG;
    t18_writer_acquire(live);
    current = t18_atomic_load64(&live->values[(uint32_t)field]);
    if (delta > UINT64_MAX - current) {
        t18_writer_release(live);
        return T18_TELEMETRY_ERR_RANGE;
    }
    next = current + delta;
    t18_writer_mark_begin(live);
    t18_atomic_store64(&live->values[(uint32_t)field], next);
    t18_writer_commit(live);
    if (out_value) *out_value = next;
    return T18_TELEMETRY_OK;
}

T18TelemetryStatus t18_telemetry_publish(T18Telemetry *live,
                                         const T18TelemetrySnapshot *values)
{
    uint32_t i;
    if (!live || !values) return T18_TELEMETRY_ERR_ARG;
    t18_writer_acquire(live);
    t18_writer_mark_begin(live);
    for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
        t18_atomic_store64(&live->values[i],
                           t18_snapshot_get(values, (T18TelemetryField)i));
    }
    t18_writer_commit(live);
    return T18_TELEMETRY_OK;
}

T18TelemetryStatus t18_telemetry_capture(const T18Telemetry *live,
                                         T18TelemetrySnapshot *out)
{
    uint32_t attempt;
    uint32_t i;
    if (!live || !out) return T18_TELEMETRY_ERR_ARG;
    memset(out, 0, sizeof(*out));
    for (attempt = 0u; attempt < 1000000u; ++attempt) {
        uint64_t seq1 = t18_atomic_load64(&live->seq);
        uint64_t values[T18_TELEMETRY_FIELD_COUNT];
        uint64_t seq2;
        if ((seq1 & 1u) != 0u) continue;
        for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
            values[i] = t18_atomic_load64(&live->values[i]);
        }
        seq2 = t18_atomic_load64(&live->seq);
        if (seq1 == seq2 && (seq2 & 1u) == 0u) {
            uint64_t snap_seq = (seq1 >> 1u) + 1u;
            out->snap_seq = snap_seq;
            for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
                t18_snapshot_set(out, (T18TelemetryField)i, values[i]);
            }
            return T18_TELEMETRY_OK;
        }
    }
    return T18_TELEMETRY_ERR_BUSY;
}

int t18_telemetry_snapshot_equal(const T18TelemetrySnapshot *a,
                                 const T18TelemetrySnapshot *b)
{
    uint32_t i;
    if (!a || !b) return 0;
    if (a->snap_seq != b->snap_seq) return 0;
    for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
        if (t18_snapshot_get(a, (T18TelemetryField)i) !=
            t18_snapshot_get(b, (T18TelemetryField)i)) {
            return 0;
        }
    }
    return 1;
}

static size_t t18_dec_digits(uint64_t value)
{
    size_t digits = 1u;
    while (value >= 10u) {
        value /= 10u;
        ++digits;
    }
    return digits;
}

static size_t t18_write_dec(char *dst, uint64_t value)
{
    char rev[20];
    size_t n = 0u;
    size_t i;
    if (value == 0u) {
        dst[0] = '0';
        return 1u;
    }
    while (value > 0u) {
        rev[n++] = (char)('0' + (int)(value % 10u));
        value /= 10u;
    }
    for (i = 0u; i < n; ++i) {
        dst[i] = rev[n - 1u - i];
    }
    return n;
}

static size_t t18_token_len(const T18FieldDesc *desc, uint64_t value)
{
    return desc->len + 1u + t18_dec_digits(value);
}

static size_t t18_make_token(const T18FieldDesc *desc,
                             uint64_t value,
                             char *dst)
{
    size_t pos = desc->len;
    memcpy(dst, desc->name, desc->len);
    dst[pos++] = '=';
    pos += t18_write_dec(dst + pos, value);
    return pos;
}

typedef struct T18LineBuilder {
    char *buf;
    size_t len;
} T18LineBuilder;

static int t18_lb_append(T18LineBuilder *b, const char *s, size_t n)
{
    if (n > (T18_TELEMETRY_LINE_CAP - 1u) - b->len) return 0;
    memcpy(b->buf + b->len, s, n);
    b->len += n;
    b->buf[b->len] = '\0';
    return 1;
}

static int t18_lb_lit(T18LineBuilder *b, const char *s)
{
    return t18_lb_append(b, s, strlen(s));
}

static int t18_lb_u64(T18LineBuilder *b, uint64_t value)
{
    char tmp[20];
    size_t n = t18_write_dec(tmp, value);
    return t18_lb_append(b, tmp, n);
}

static int t18_lb_2d(T18LineBuilder *b, uint32_t value)
{
    char tmp[2];
    if (value > 99u) return 0;
    tmp[0] = (char)('0' + (int)(value / 10u));
    tmp[1] = (char)('0' + (int)(value % 10u));
    return t18_lb_append(b, tmp, 2u);
}

static int t18_lb_start_line(T18LineBuilder *b,
                             uint64_t seq,
                             uint32_t part,
                             uint32_t total)
{
    int ok;
    b->len = 0u;
    b->buf[0] = '\0';
    ok = t18_lb_lit(b, "T18TEL seq=");
    ok = ok && t18_lb_u64(b, seq);
    ok = ok && t18_lb_lit(b, " part=");
    ok = ok && t18_lb_2d(b, part);
    ok = ok && t18_lb_lit(b, "/");
    ok = ok && t18_lb_2d(b, total);
    ok = ok && t18_lb_lit(b, " ");
    return ok;
}

T18TelemetryStatus t18_telemetry_format_log(const T18TelemetrySnapshot *snap,
                                            T18TelemetryLog *out)
{
    size_t header_len;
    size_t payload_cap;
    uint32_t total_parts = 1u;
    size_t used = 0u;
    uint32_t part = 1u;
    uint32_t i;
    T18LineBuilder b;
    if (!snap || !out) return T18_TELEMETRY_ERR_ARG;
    memset(out, 0, sizeof(*out));

    header_len = 23u + t18_dec_digits(snap->snap_seq);
    if (header_len + 1u >= T18_TELEMETRY_LINE_MAX) {
        return T18_TELEMETRY_ERR_CAPACITY;
    }
    payload_cap = T18_TELEMETRY_LINE_MAX - 1u - header_len;

    for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
        size_t tok_len = t18_token_len(&g_t18_fields[i],
                                       t18_snapshot_get(snap, (T18TelemetryField)i));
        if (tok_len > payload_cap) return T18_TELEMETRY_ERR_CAPACITY;
        if (used == 0u) {
            used = tok_len;
        } else if (used + 1u + tok_len <= payload_cap) {
            used += 1u + tok_len;
        } else {
            ++total_parts;
            used = tok_len;
        }
    }
    if (total_parts > T18_TELEMETRY_MAX_PARTS) {
        return T18_TELEMETRY_ERR_CAPACITY;
    }

    out->line_count = total_parts;
    b.buf = out->lines[0];
    b.len = 0u;
    if (!t18_lb_start_line(&b, snap->snap_seq, part, total_parts)) {
        memset(out, 0, sizeof(*out));
        return T18_TELEMETRY_ERR_CAPACITY;
    }
    used = 0u;
    for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
        char token[64];
        size_t tok_len = t18_make_token(
            &g_t18_fields[i],
            t18_snapshot_get(snap, (T18TelemetryField)i),
            token);
        if (used == 0u) {
            if (!t18_lb_append(&b, token, tok_len)) {
                memset(out, 0, sizeof(*out));
                return T18_TELEMETRY_ERR_CAPACITY;
            }
            used = tok_len;
        } else if (used + 1u + tok_len <= payload_cap) {
            if (!t18_lb_lit(&b, " ") ||
                !t18_lb_append(&b, token, tok_len)) {
                memset(out, 0, sizeof(*out));
                return T18_TELEMETRY_ERR_CAPACITY;
            }
            used += 1u + tok_len;
        } else {
            if (!t18_lb_lit(&b, "\n") ||
                b.len > T18_TELEMETRY_LINE_MAX) {
                memset(out, 0, sizeof(*out));
                return T18_TELEMETRY_ERR_CAPACITY;
            }
            ++part;
            b.buf = out->lines[part - 1u];
            if (!t18_lb_start_line(&b, snap->snap_seq, part, total_parts) ||
                !t18_lb_append(&b, token, tok_len)) {
                memset(out, 0, sizeof(*out));
                return T18_TELEMETRY_ERR_CAPACITY;
            }
            used = tok_len;
        }
    }
    if (!t18_lb_lit(&b, "\n") || b.len > T18_TELEMETRY_LINE_MAX) {
        memset(out, 0, sizeof(*out));
        return T18_TELEMETRY_ERR_CAPACITY;
    }
    if (part != total_parts) {
        memset(out, 0, sizeof(*out));
        return T18_TELEMETRY_ERR_CAPACITY;
    }
    return T18_TELEMETRY_OK;
}

static int t18_parse_dec(const char *s,
                         size_t start,
                         size_t end,
                         uint64_t *out)
{
    uint64_t value = 0u;
    size_t i;
    if (start >= end) return 0;
    for (i = start; i < end; ++i) {
        unsigned char c = (unsigned char)s[i];
        uint64_t digit;
        if (c < (unsigned char)'0' || c > (unsigned char)'9') return 0;
        digit = (uint64_t)(c - (unsigned char)'0');
        if (value > (UINT64_MAX - digit) / 10u) return -1;
        value = value * 10u + digit;
    }
    *out = value;
    return 1;
}

typedef struct T18ParsedHeader {
    uint64_t seq;
    uint32_t part;
    uint32_t total;
    size_t payload_start;
    size_t payload_end;
} T18ParsedHeader;

static T18TelemetryStatus t18_parse_header(const char *line,
                                           T18ParsedHeader *hdr)
{
    size_t len;
    size_t end;
    size_t pos;
    size_t start;
    uint64_t seq = 0u;
    uint64_t part = 0u;
    uint64_t total = 0u;
    int rc;

    if (!line || !hdr) return T18_TELEMETRY_ERR_ARG;
    len = strlen(line);
    if (len > T18_TELEMETRY_LINE_MAX) return T18_TELEMETRY_ERR_RANGE;
    if (len == 0u) return T18_TELEMETRY_ERR_FORMAT;
    end = len;
    if (line[end - 1u] == '\n') {
        --end;
        if (end > 0u && line[end - 1u] == '\r') --end;
    }
    if (end < 24u) return T18_TELEMETRY_ERR_FORMAT;
    if (memcmp(line, "T18TEL seq=", 11u) != 0) {
        return T18_TELEMETRY_ERR_FORMAT;
    }
    pos = 11u;
    start = pos;
    while (pos < end && line[pos] != ' ') ++pos;
    if (pos >= end) return T18_TELEMETRY_ERR_FORMAT;
    rc = t18_parse_dec(line, start, pos, &seq);
    if (rc < 0) return T18_TELEMETRY_ERR_RANGE;
    if (rc == 0) return T18_TELEMETRY_ERR_FORMAT;
    ++pos;

    if (end - pos < 5u || memcmp(line + pos, "part=", 5u) != 0) {
        return T18_TELEMETRY_ERR_FORMAT;
    }
    pos += 5u;
    start = pos;
    while (pos < end && line[pos] != '/') ++pos;
    if (pos >= end) return T18_TELEMETRY_ERR_FORMAT;
    rc = t18_parse_dec(line, start, pos, &part);
    if (rc < 0) return T18_TELEMETRY_ERR_RANGE;
    if (rc == 0) return T18_TELEMETRY_ERR_FORMAT;
    ++pos;

    start = pos;
    while (pos < end && line[pos] != ' ') ++pos;
    if (pos >= end) return T18_TELEMETRY_ERR_FORMAT;
    rc = t18_parse_dec(line, start, pos, &total);
    if (rc < 0) return T18_TELEMETRY_ERR_RANGE;
    if (rc == 0) return T18_TELEMETRY_ERR_FORMAT;
    ++pos;

    if (part == 0u || total == 0u ||
        part > T18_TELEMETRY_MAX_PARTS ||
        total > T18_TELEMETRY_MAX_PARTS ||
        part > total) {
        return T18_TELEMETRY_ERR_SEQUENCE;
    }
    hdr->seq = seq;
    hdr->part = (uint32_t)part;
    hdr->total = (uint32_t)total;
    hdr->payload_start = pos;
    hdr->payload_end = end;
    return T18_TELEMETRY_OK;
}

static int t18_find_field(const char *name,
                          size_t len,
                          T18TelemetryField *out)
{
    uint32_t i;
    for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
        if (g_t18_fields[i].len == len &&
            memcmp(g_t18_fields[i].name, name, len) == 0) {
            *out = g_t18_fields[i].field;
            return 1;
        }
    }
    return 0;
}

static T18TelemetryStatus t18_parse_fields(const char *line,
                                           const T18ParsedHeader *hdr,
                                           uint64_t values[T18_TELEMETRY_FIELD_COUNT],
                                           uint32_t *seen_mask)
{
    size_t pos = hdr->payload_start;
    size_t end = hdr->payload_end;
    if (pos >= end) return T18_TELEMETRY_ERR_FIELD;
    while (pos < end) {
        size_t tok_start = pos;
        size_t tok_end;
        size_t eq;
        size_t name_len;
        T18TelemetryField field;
        uint64_t value = 0u;
        uint32_t bit;
        int rc;
        while (pos < end && line[pos] != ' ') ++pos;
        tok_end = pos;
        eq = tok_start;
        while (eq < tok_end && line[eq] != '=') ++eq;
        if (eq == tok_start || eq >= tok_end) {
            return T18_TELEMETRY_ERR_FORMAT;
        }
        name_len = eq - tok_start;
        if (!t18_find_field(line + tok_start, name_len, &field)) {
            return T18_TELEMETRY_ERR_FIELD;
        }
        bit = 1u << (uint32_t)field;
        if ((*seen_mask & bit) != 0u) return T18_TELEMETRY_ERR_FIELD;
        rc = t18_parse_dec(line, eq + 1u, tok_end, &value);
        if (rc < 0) return T18_TELEMETRY_ERR_RANGE;
        if (rc == 0) return T18_TELEMETRY_ERR_FORMAT;
        values[(uint32_t)field] = value;
        *seen_mask |= bit;
        if (pos < end) {
            ++pos;
            if (pos >= end) return T18_TELEMETRY_ERR_FORMAT;
        }
    }
    return T18_TELEMETRY_OK;
}

static void t18_snapshot_assign(T18TelemetrySnapshot *out,
                                uint64_t seq,
                                const uint64_t values[T18_TELEMETRY_FIELD_COUNT])
{
    uint32_t i;
    out->snap_seq = seq;
    for (i = 0u; i < T18_TELEMETRY_FIELD_COUNT; ++i) {
        t18_snapshot_set(out, (T18TelemetryField)i, values[i]);
    }
}

T18TelemetryStatus t18_telemetry_parse_log(const char *const *lines,
                                           size_t line_count,
                                           T18TelemetrySnapshot *out)
{
    uint64_t values[T18_TELEMETRY_FIELD_COUNT];
    uint32_t seen_mask = 0u;
    uint32_t parts_mask = 0u;
    uint32_t total = 0u;
    uint64_t seq = 0u;
    size_t i;

    if (!lines || !out) return T18_TELEMETRY_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (line_count == 0u || line_count > T18_TELEMETRY_MAX_PARTS) {
        return T18_TELEMETRY_ERR_SEQUENCE;
    }
    memset(values, 0, sizeof(values));

    for (i = 0u; i < line_count; ++i) {
        T18ParsedHeader hdr;
        T18TelemetryStatus st;
        uint32_t bit;
        if (!lines[i]) return T18_TELEMETRY_ERR_ARG;
        st = t18_parse_header(lines[i], &hdr);
        if (st != T18_TELEMETRY_OK) return st;
        if (i == 0u) {
            seq = hdr.seq;
            total = hdr.total;
        } else if (hdr.seq != seq || hdr.total != total) {
            return T18_TELEMETRY_ERR_SEQUENCE;
        }
        bit = 1u << (hdr.part - 1u);
        if ((parts_mask & bit) != 0u) return T18_TELEMETRY_ERR_SEQUENCE;
        parts_mask |= bit;
        st = t18_parse_fields(lines[i], &hdr, values, &seen_mask);
        if (st != T18_TELEMETRY_OK) return st;
    }

    if (total == 0u || line_count != (size_t)total) {
        return T18_TELEMETRY_ERR_SEQUENCE;
    }
    if (parts_mask != ((1u << total) - 1u)) {
        return T18_TELEMETRY_ERR_SEQUENCE;
    }
    if (seen_mask != ((1u << T18_TELEMETRY_FIELD_COUNT) - 1u)) {
        return T18_TELEMETRY_ERR_FIELD;
    }
    t18_snapshot_assign(out, seq, values);
    return T18_TELEMETRY_OK;
}

T18TelemetryStatus t18_telemetry_parse_stream_seq(
    const char *const *lines,
    size_t line_count,
    uint64_t snap_seq,
    T18TelemetrySnapshot *out,
    size_t *out_matched_lines)
{
    uint64_t values[T18_TELEMETRY_FIELD_COUNT];
    uint32_t seen_mask = 0u;
    uint32_t parts_mask = 0u;
    uint32_t total = 0u;
    size_t matched = 0u;
    int found = 0;
    size_t i;

    if (out_matched_lines) *out_matched_lines = 0u;
    if (!lines || !out) return T18_TELEMETRY_ERR_ARG;
    memset(out, 0, sizeof(*out));
    memset(values, 0, sizeof(values));

    for (i = 0u; i < line_count; ++i) {
        T18ParsedHeader hdr;
        T18TelemetryStatus st;
        uint32_t bit;
        if (!lines[i]) return T18_TELEMETRY_ERR_ARG;
        st = t18_parse_header(lines[i], &hdr);
        if (st != T18_TELEMETRY_OK) return st;
        if (hdr.seq != snap_seq) continue;
        if (!found) {
            total = hdr.total;
            found = 1;
        } else if (hdr.total != total) {
            return T18_TELEMETRY_ERR_SEQUENCE;
        }
        bit = 1u << (hdr.part - 1u);
        if ((parts_mask & bit) != 0u) return T18_TELEMETRY_ERR_SEQUENCE;
        parts_mask |= bit;
        st = t18_parse_fields(lines[i], &hdr, values, &seen_mask);
        if (st != T18_TELEMETRY_OK) return st;
        ++matched;
    }
    if (out_matched_lines) *out_matched_lines = matched;
    if (!found || total == 0u || matched != (size_t)total) {
        return T18_TELEMETRY_ERR_SEQUENCE;
    }
    if (parts_mask != ((1u << total) - 1u)) {
        return T18_TELEMETRY_ERR_SEQUENCE;
    }
    if (seen_mask != ((1u << T18_TELEMETRY_FIELD_COUNT) - 1u)) {
        return T18_TELEMETRY_ERR_FIELD;
    }
    t18_snapshot_assign(out, snap_seq, values);
    return T18_TELEMETRY_OK;
}
