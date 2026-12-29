/* T29-B host shadow glue. Included once from host/t14_add.inc (b04_probe.c).
 * Default mode is OFF.  In shadow mode the original CPU 419210 helper always
 * runs first and is the only writer to guest memory; the private shader is
 * dispatched on copied before/source spans and compared byte-for-byte against
 * the CPU result.  Any rejection, backend error or mismatch disables shadow
 * mode permanently; it never suppresses or replaces the CPU write. */
#include "t29b_add.h"

typedef struct {
    uint32_t mode;          /* 0 OFF, 1 SHADOW, 2 disabled after error */
    bool busy;
    uint32_t rejected, checked, mismatches, errors, fallbacks;
    uint32_t first_bad, first_cpu, first_gpu;
    uint32_t copy_words;
    uint64_t bytes_checked;
    T29bCmd cmd;
    uint32_t before[T29B_MAX_WORDS];
    uint32_t src[T29B_MAX_WORDS];
    uint32_t after[T29B_MAX_WORDS];
} T29bHostState;

static T29bHostState t29b_host;

static void t29b_host_emit(const char *line) {
    if (!line || !line[0]) return;
#ifdef __SWITCH__
    b04_sw_evidence(line);
#else
#ifdef B04_T29B_TEST_STDIO
    fprintf(stderr, "%s\n", line);
#else
    (void)line;
#endif
#endif
}

static void t29b_host_report(void) {
    char line[240];
    snprintf(line, sizeof(line),
             "T29B_SHADOW mode=%u checked=%u bytes=%llu rejected=%u "
             "mismatch=%u error=%u fallback=%u first_bad=%u cpu=%u gpu=%u",
             t29b_host.mode, t29b_host.checked,
             (unsigned long long)t29b_host.bytes_checked,
             t29b_host.rejected, t29b_host.mismatches, t29b_host.errors,
             t29b_host.fallbacks, t29b_host.first_bad,
             t29b_host.first_cpu, t29b_host.first_gpu);
    t29b_host_emit(line);
}

/* Called once from b04_t14_add_init().  File name matches the other Plan B
 * diagnostic switches: absent/off/unknown => OFF (no runtime change). */
static void t29b_host_init(void) {
    char opt[32] = {0};
#ifdef __SWITCH__
    FILE *f = fopen("sdmc:/muramasa/b04-t29b.txt", "rb");
    if (f) {
        if (!fgets(opt, sizeof(opt), f)) opt[0] = 0;
        fclose(f);
        opt[strcspn(opt, "\r\n")] = 0;
    }
#else
    const char *v = getenv("B04_T29B");
    if (v && strlen(v) < sizeof(opt)) memcpy(opt, v, strlen(v) + 1u);
#endif
    memset(&t29b_host, 0, sizeof(t29b_host));
    t29b_host.first_bad = UINT32_MAX;
    if (!strcmp(opt, "shadow")) {
        t29b_host.mode = 1u;
        t29b_host_emit("T29B_ON mode=shadow switch=b04-t29b.txt default=OFF takeover=none");
    }
}

/* kind uses the existing T14_* numbering from t14_add.h:
 * 0 = solid, 1 = page, 2 = linear. */
static bool t29b_host_begin(unsigned kind, const uint8_t *dst,
                            const uint8_t *src, uint32_t src_words,
                            uint32_t bytes, uint32_t phase, uint32_t step,
                            uint64_t fixed) {
    T29bHostState *h = &t29b_host;
    if (h->mode != 1u || h->busy || !dst || !bytes ||
        (bytes & 3u) || bytes > T29B_MAX_BYTES || kind > 2u) {
        if (h->mode == 1u && !h->busy) ++h->rejected;
        return false;
    }
    T29bCmd c;
    memset(&c, 0, sizeof(c));
    c.words = bytes >> 2;
    uint32_t copy_words = 0;
    if (kind == 0u) {
        c.mode = T29B_CMD_SOLID;
        c.color0 = (uint32_t)fixed;
        c.color1 = (uint32_t)(fixed >> 32);
    } else if (kind == 2u) {
        c.mode = T29B_CMD_LINEAR;
        if (!src || src_words < c.words) { ++h->rejected; return false; }
        copy_words = c.words;
    } else {
        c.mode = T29B_CMD_PAGE;
        c.phase = phase;
        c.step = step;
        if (!src || !src_words) { ++h->rejected; return false; }
        int64_t delta = step <= INT32_MAX ? (int64_t)step :
                        (int64_t)step - 4294967296LL;
        int64_t end = (int64_t)phase + delta * (int64_t)(c.words - 1u);
        if (end < 0 || end > 4294967295LL) { ++h->rejected; return false; }
        uint32_t a = phase >> 16, b = (uint32_t)end >> 16;
        uint32_t hi = a > b ? a : b;
        if (hi >= src_words || hi >= T29B_MAX_WORDS) {
            ++h->rejected;
            return false;
        }
        copy_words = hi + 1u;
    }
    if (!t29b_cmd_valid(&c, copy_words, src, dst)) {
        ++h->rejected;
        return false;
    }
    memcpy(h->before, dst, bytes);
    if (copy_words) memcpy(h->src, src, (size_t)copy_words * 4u);
    h->cmd = c;
    h->copy_words = copy_words;
    h->busy = true;
    return true;
}

static void t29b_host_finish(const uint8_t *dst) {
    T29bHostState *h = &t29b_host;
    if (!h->busy) return;
    h->busy = false;
    uint32_t bytes = h->cmd.words * 4u;
    int rc;
#if defined(__SWITCH__) && defined(B04_GPU)
    rc = b04_t29b_gpu_submit(&h->cmd, h->src, h->before, h->after);
#else
    rc = T29B_UNAVAILABLE;
#endif
    if (rc != T29B_OK) {
        if (rc == T29B_UNAVAILABLE) ++h->fallbacks;
        else ++h->errors;
        h->mode = 2u;
        t29b_host_emit(rc == T29B_UNAVAILABLE ?
                       "T29B_SHADOW_STOP reason=backend_unavailable fallback=cpu" :
                       rc == T29B_REJECTED ?
                       "T29B_SHADOW_STOP reason=submit_rejected fallback=cpu" :
                       "T29B_SHADOW_STOP reason=gpu_error fallback=cpu");
        t29b_host_report();
        return;
    }
    ++h->checked;
    h->bytes_checked += bytes;
    const uint8_t *gpu = (const uint8_t *)h->after;
    if (memcmp(gpu, dst, bytes) != 0) {
        uint32_t i = 0;
        while (i < bytes && gpu[i] == dst[i]) ++i;
        h->mismatches = 1u;
        h->first_bad = i;
        h->first_cpu = dst[i];
        h->first_gpu = gpu[i];
        h->mode = 2u;
        t29b_host_emit("T29B_MISMATCH shadow result differs from CPU; fallback=cpu");
        t29b_host_report();
        return;
    }
    if (h->checked == 1u || (h->checked & 255u) == 0u) t29b_host_report();
}
