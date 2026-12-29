#ifndef B04_REPORT_H
#define B04_REPORT_H

#include "b04_probe.h"

typedef void (*B04EmitFn)(void *ctx, const char *line);

typedef struct {
    const char *platform;
    const char *host;
    uint32_t stack_top;
    uint32_t initial_cookie_lo;
    uint32_t initial_cookie_hi;
    uint32_t cookie_before_lo;
    uint32_t cookie_before_hi;
    uint32_t cookie_after_lo;
    uint32_t cookie_after_hi;
    uint32_t saved_caller_ebp;
    uint32_t startupinfo_field_cb;
    uint32_t startupinfo_field_flags;
    uint32_t startupinfo_field_show;
    int cross_check_is_same_clock;
} B04ReportContext;

int b04_report(const B04RunResult *got, const B04ReportContext *ctx,
               B04EmitFn emit, void *emit_ctx);

const char *b04_status_name(B04StopStatus status);
const char *b04_stop_reason(B04StopStatus status);

#endif
