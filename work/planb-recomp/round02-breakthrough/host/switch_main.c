/*
 * B04 postheap ARM64/libnx runtime harness.
 *
 * Same generated C/layout as the Windows x64 harness.  The five cookie
 * imports use real libnx platform services.  GetStartupInfoA is implemented
 * honestly from the guest launch environment: cb=0x44, no optional resources,
 * dwFlags=0 and no standard handles advertised.  GetProcessHeap is a stable
 * opaque guest token for a host-owned process-heap backend; HeapAlloc maps a
 * checked guest pointer to the actual libnx allocator.
 */
#include "b04_probe.h"
#include "t14_capture.h"
#include "b04_layout.h"
#include "b04_report.h"
#include "stb/b04_font_stb.h"
#include "b04_build_id.h"
#include "m15_1.h"
#include "t26_api.h"
#include "s11_api.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/iosupport.h>
#include <errno.h>
#include <reent.h>
#include <switch.h>
#include <arm_neon.h>
#ifdef B04_GPU
#include "gpu/gpu.h"
#include "gpu/t11.h"
#include "gpu/t15_resident.h"
static bool sw_gpu;
static uint32_t sw_overlay[1280 * 720];
static uint64_t sw_cpu_copy_ticks;
static _Atomic uint64_t sw_cursor_snapshot;
static void sw_publish_cursor(void);
#endif

#include "t15_window.inc"

/* libnx installs a newlib write hook that only forwards to an nxlink host and
 * silently drops the bytes when none is connected, so every fprintf(stderr)
 * diagnostic in this harness was invisible on the Switch target while being
 * the primary evidence on Win64.  Route the hook to svcOutputDebugString: the
 * emulator's log (and nxlink on real hardware) then shows the same lines.
 *
 * PLANB-47: the console keeps only *milestone* lines.  The Win64 diagnostics
 * exist to make an stderr file greppable, and newlib's printf engine issues one
 * _write_r() per conversion, so a single fight of diagnostics became 5-15
 * svcOutputDebugString supervisor calls, each one an emulator log write.  Two
 * changes:
 *   1. whole lines are assembled per thread and forwarded once (one supervisor
 *      call per log line instead of one per printf conversion), and
 *   2. only the milestone families below are forwarded at all.
 * Measured over the same 120 s of guest execution (logs/ryujinx-planb47/
 * run-milestones.log vs run-verbose.log): 56 forward calls / 8 KiB against
 * 8,330 calls / 558 KiB.  Ryujinx's own wall clock did not move -- the boot
 * phase is interpreter-bound, not log-bound -- but on real hardware every
 * avoided svcOutputDebugString is a supervisor call plus an nxlink write, and
 * the console log is now readable.
 * Lines that explain a stop are kept: on the console they are the only crash
 * evidence there is. */
static const char *const g_sw_milestone_prefix[] = {
    "SWITCH_",          /* SWITCH_ROOTS, SWITCH_TLSGUARD, SWITCH_STAGE */
    "STACKMAP",
    "NATIVE_LEAVES",    /* PLANB-49 T8: native-vs-lifted self-test verdict */
    "RUN_T0",           /* PLANB-49 T8: budget/config and native_leaves flag */
    "CPU_STATE",        /* PLANB-49 T1: .tdata initialiser check */
    "NPA_CACHE",        /* PLANB-49 T5: archive opens vs cache hits */
    "LIVE ",            /* out-of-band watchdog, every 5 s */
    "GATE ",            /* PLANB-53 B2: 0x534818 render-gate provenance */
    "SCHED ",           /* PLANB-54: guest 1 ms sleep latency, 5 s window */
    "FRAME_EVENT",
    "PRESENT_FRAME",
    "PRESENT_AFFINITY",
    "AUTOADVANCE",        /* scripted input, when an SD fixture enables it */
    "AUTOCLICK",
    "WM_TIMER",        /* PLANB-52 Step 3: SetTimer/KillTimer/WM_TIMER proof */
    "SETTIMER",        /* PLANB-52 Step 3: guest-side SetTimer calls */
    "WORKER_STOP",
    "HORIZONTAL",      /* PLANB-51: text layout mode + per-script rewrite */
    "STB_FONT",
    "MUTEX_",          /* PLANB-50 B2: fair-handoff ticket lifecycle */
    "MURAMASA_B04_",    /* terminal markers */
    "AUDIO_OUT",
    "M15",              /* PLANB-M15-1 collector: on/off, calibration, verdicts */
    "M16",              /* PLANB-M16 loading telemetry: mount/stats/img */
    "NATIMG",           /* PLANB NS1 playability: native PNG/JPEG decoder stats */
    /* Stop evidence: without these a console failure has no description. */
    "INVALID_MEM", "UNSUPPORTED_API", "UNTRANS ", "HOST_CRASH",
    "SPAWNFAIL", "AUTOADVANCE_BAD"
};
#define B04_SW_LOG_LINE_MAX 1024u
static _Thread_local char g_sw_log_line[B04_SW_LOG_LINE_MAX];
static _Thread_local size_t g_sw_log_used;

static int sw_log_is_milestone(const char *p, size_t len)
{
    for (size_t i = 0; i < sizeof(g_sw_milestone_prefix) / sizeof(g_sw_milestone_prefix[0]); ++i) {
        size_t n = strlen(g_sw_milestone_prefix[i]);
        if (n <= len && memcmp(p, g_sw_milestone_prefix[i], n) == 0) return 1;
    }
    return 0;
}

/* A/B switch for measurements: with sdmc:/muramasa/b04-verbose.txt present the
 * console gets every diagnostic again (the pre-PLANB-47 behaviour), which is
 * how the cost of the per-call diagnostics was measured. */
static int sw_log_verbose(void)
{
    static int mode = -1;
    if (mode < 0) {
        FILE *f = fopen("sdmc:/muramasa/b04-verbose.txt", "rb");
        mode = (f != NULL);
        if (f != NULL) fclose(f);
    }
    return mode;
}

static void sw_log_flush(void)
{
    if (g_sw_log_used > 0u &&
        (sw_log_is_milestone(g_sw_log_line, g_sw_log_used) || sw_log_verbose())) {
        svcOutputDebugString(g_sw_log_line, g_sw_log_used);
    }
    g_sw_log_used = 0u;
}

ssize_t _write_r(struct _reent *r, int fd, const void *ptr, size_t len)
{
    if (ptr != NULL && len > 0u && (fd == 1 || fd == 2)) {
        const char *p = (const char *)ptr;
        for (size_t i = 0; i < len; ++i) {
            if (g_sw_log_used + 1u >= B04_SW_LOG_LINE_MAX) {
                /* Overlong line: judge its head, then let the continuation
                 * fragments start fresh (they can only add noise). */
                sw_log_flush();
            }
            g_sw_log_line[g_sw_log_used++] = p[i];
            if (p[i] == '\n') sw_log_flush();
        }
        return (ssize_t)len;
    }
    /* PLANB-50 B3a: every *other* descriptor is a real file.
     *
     * The hook above exists only to forward stdout/stderr to
     * svcOutputDebugString.  It used to return len for every descriptor and
     * never touch the devoptab, which silently discarded every byte the guest
     * (or this harness) wrote to the SD card: savedata files and the
     * sdmc:/muramasa/frames BMP dumps were created but always zero bytes long
     * because newlib believed the write had succeeded.  Delegate to the same
     * devoptab writer devkitPro's _write_r would have used, so file output is
     * real again while the console filter stays intact. */
    {
        __handle *h = __get_handle(fd);
        const devoptab_t *dev;
        if (h == NULL) {
            if (r != NULL) r->_errno = EBADF;
            return -1;
        }
        dev = devoptab_list[h->device];
        if (dev == NULL || dev->write_r == NULL) {
            if (r != NULL) r->_errno = ENOSYS;
            return -1;
        }
        return dev->write_r(r, h->fileStruct, (const char *)ptr, len);
    }
}

static uint8_t guest_image[B04_IMAGE_SIZE];
static uint8_t guest_stack[B04_STACK_SIZE];
static uint8_t guest_teb[B04_TEB_SIZE];
static uint8_t guest_aux[B04_AUX_SIZE];

static void emit_line(void *ctx, const char *line)
{
    /* Console copy goes through the milestone filter in _write_r(); the JSONL
     * evidence file still receives every line verbatim. */
    fputs(line, stderr);
    if (ctx) {
        fputs(line, (FILE *)ctx);
    }
}

/* --- PLANB-47: Ryujinx 1.4.0 GetThreadName() reads our emulated registers ---
 *
 * The 0xC00000FD at 0x4D9ED9 was not a fault in the lifted guest code.  The
 * first time Ryujinx 1.4.0 schedules a guest thread, KScheduler.Schedule()
 * calls KThread.GetThreadName(), which decodes the *official SDK* thread-type
 * block:
 *
 *     p  = CpuMemory.Read<ulong>(TlsAddress + 0x1F8);   // libnx ThreadVars.tls_tp
 *     v  = CpuMemory.Read<ushort>(p + 70);
 *     nm = CpuMemory.Read<ulong>(p + 424);              // "thread name" pointer
 *     ... then reads the name string at nm ...
 *
 * libnx keeps its 0x20-byte ThreadVars at TlsAddress + 0x1E0, so
 * TlsAddress + 0x1F8 is ThreadVars.tls_tp = (compiler TLS segment base - TCB).
 * p + 424 is therefore compiler-TLS offset 408 -- in this port exactly
 * g_edx/g_ecx, two live emulated x86 registers -- and p + 70 is offset 54,
 * inside g_fp_stack.  Ryujinx builds a 64-bit "name" pointer out of edx:ecx,
 * finds it unmapped, and KProcess.InvalidAccessHandler answers by printing the
 * guest stack trace, which calls GetThreadName() again ... forever.  The host
 * stack overflows and Ryujinx.exe dies with STATUS_STACK_OVERFLOW right after
 * the last line the guest managed to log.
 *
 * b04_nx_tls_name_guard (the first member of the PLANB-49 B04CpuState, so it
 * sits at compiler-TLS offset 0) is *initialised* TLS data, so it lands in
 * .tdata ahead of every emulated register and holds compiler-TLS offsets 54
 * and 408 at zero: version 0 + NULL name pointer, which GetThreadName()
 * decodes as "this thread is not named" and returns the empty string.
 *
 * This function proves the layout on every boot instead of trusting it; the
 * declaration and B04_NX_TLS_GUARD_SIZE come from b04_probe.h. */
static void b04_nx_tls_name_guard_report(void)
{
    const unsigned char *tls_slot = (const unsigned char *)armGetTls();
    uint64_t tls_tp = 0;
    uint16_t version = 0;
    uint64_t name_ptr = 0;
    const unsigned char *guard = (const unsigned char *)b04_nx_tls_name_guard;
    long guard_delta = 0;
    long a_at = -1, b_at = -1;
    int a_in = 0, b_in = 0;
    int mapped = 0;
    MemoryInfo mi;
    u32 page_info = 0;
    if (tls_slot != NULL) {
        memcpy(&tls_tp, tls_slot + 0x1F8, sizeof(tls_tp));
    }
    if (tls_tp != 0u && guard != NULL) {
        /* Offsets are reported relative to the guard block, which is what the
         * check has to be independent of: both bases move between builds. */
        guard_delta = (long)(guard - (const unsigned char *)(uintptr_t)tls_tp);
        a_at = (long)(((const unsigned char *)(uintptr_t)(tls_tp + 70u)) - guard);
        b_at = (long)(((const unsigned char *)(uintptr_t)(tls_tp + 424u)) - guard);
        a_in = a_at >= 0 && a_at + 2 <= (long)B04_NX_TLS_GUARD_SIZE;
        b_in = b_at >= 0 && b_at + 8 <= (long)B04_NX_TLS_GUARD_SIZE;
    }
    memset(&mi, 0, sizeof(mi));
    if (a_in && b_in &&
        R_SUCCEEDED(svcQueryMemory(&mi, &page_info, (uint64_t)(uintptr_t)(tls_tp + 424u))) &&
        (mi.type & 0xFFu) != (u32)MemType_Unmapped) {
        mapped = 1;
        memcpy(&version, guard + a_at, sizeof(version));
        memcpy(&name_ptr, guard + b_at, sizeof(name_ptr));
        if (version != 0u || name_ptr != 0u) {
            /* Never expected: the block is constant zero data.  Repair the two
             * words anyway so a future layout accident cannot brick a console. */
            const uint16_t zero16 = 0u;
            const uint64_t zero64 = 0u;
            memcpy((void *)(guard + a_at), &zero16, sizeof(zero16));
            memcpy((void *)(guard + b_at), &zero64, sizeof(zero64));
            version = 0u;
            name_ptr = 0u;
        }
    }
    fprintf(stderr,
            "SWITCH_TLSGUARD tls_tp=%p guard_from_tls_tp=%ld guard=%u "
            "read_a=+%ld read_b=+%ld mapped=%d version=0x%04x name=%p ok=%d\n",
            (void *)(uintptr_t)tls_tp, guard_delta, (unsigned)B04_NX_TLS_GUARD_SIZE,
            a_at, b_at, mapped, (unsigned)version, (void *)(uintptr_t)name_ptr,
            (a_in && b_in && mapped && version == 0u && name_ptr == 0u));
    fflush(stderr);
}

/* mkdir -p for the SD-card roots.  "sdmc:/muramasa/savedata" must not treat
 * the colon as a separator, so only '/' and '\\' split levels. */
static void b04_switch_mkdir_p(const char *path)
{
    char buf[300];
    size_t n;
    if (path == NULL || path[0] == 0) return;
    n = strlen(path);
    if (n + 1u > sizeof(buf)) return;
    memcpy(buf, path, n + 1u);
    for (size_t i = 1u; i < n; ++i) {
        if (buf[i] == '/' || buf[i] == '\\') {
            char saved = buf[i];
            buf[i] = 0;
            mkdir(buf, 0777);
            buf[i] = saved;
        }
    }
    mkdir(buf, 0777);
}

/* --- Switch ARM64 Native libnx Framebuffer (RGBA8888) ---
 *
 * PLANB-55 M4: the guest surface is 1024x576 and the panel wants 720p/1080p.
 * Until this batch the host always asked libnx for a 1280x720 swapchain and
 * spent 5.6 s of Segment 2 (42% of the whole segment) stretching 1024x576 to
 * 1280x720 in CPU integer math.  Horizon OS already owns a hardware scaler:
 * a 1024x576 swapchain is composited to the panel by the display pipeline, so
 * asking for 576p turns every present into a row copy (BGRA -> RGBA8888 with
 * alpha forced to 0xFF) and the 4:5 kernel disappears from the guest's
 * critical path entirely.
 *
 * The decision is a marker-file toggle because the emulator and real hardware
 * may disagree:
 *   sdmc:/muramasa/b04-fb720.txt  -> force the legacy 1280x720 CPU scale
 *   sdmc:/muramasa/b04-fb576.txt  -> force 1024x576 direct output
 *   neither                      -> try 1024x576, fall back to 1280x720
 *                                   if framebufferCreate/framebufferMakeLinear
 *                                   refuses it (logged, never silent).
 * g_sw_fb_direct is only ever 1 when the swapchain really is the guest size. */
#define B04_SW_FB_LEGACY_W 1280
#define B04_SW_FB_LEGACY_H 720
#define B04_SW_FB_NATIVE_W 1024
#define B04_SW_FB_NATIVE_H 576
static Framebuffer g_sw_fb;
static int g_sw_fb_ready = 0;
static int g_sw_fb_failed = 0;
static int g_sw_fb_w = B04_SW_FB_LEGACY_W;
static int g_sw_fb_h = B04_SW_FB_LEGACY_H;
static int g_sw_fb_direct;      /* 1 = swapchain is exactly 1024x576 */
static int g_sw_fb_want_576 = 1;
static const char *g_sw_fb_mode_src = "auto";
static uint32_t g_sw_fb_stride_px;   /* first observed line stride, pixels */
static uint64_t g_sw_boot_ms;   /* set by main(), used by stage/present logs */
static uint64_t g_sw_entry_ms;  /* PLANB-55: monotonic clock at the first line of main() */
static uint64_t b04_sw_now_ms(void);   /* defined with the boot stages below */

/* PLANB-49 T6: boot progress overlay.
 *
 * Before any guest frame there was no framebuffer at all, so the console sat
 * on a black screen for the whole boot (3:41 on Ryujinx before the first
 * non-black frame).  The framebuffer is now created right after the image is
 * loaded, and the existing 100 ms supervisor thread paints a loading screen
 * with a built-in 5x7 bitmap font -- no pl:u shared font, no heap, no guest
 * memory.
 *
 * Framebuffer ownership: the instant the engine presents its first real
 * frame, g_sw_fb_game_owns latches to 1 and this overlay never touches the
 * NWindow again.  The flag is re-checked after framebufferBegin() so a draw
 * that raced with that first frame is discarded instead of flickering. */
static _Atomic int g_sw_fb_game_owns = 0;

/* PLANB-M15-1: tick-count registration handles (0 = not registered).
 * Declared early because the input/sched/monitor/presenter/audio start and
 * stop helpers below all register and unregister their live thread handle. */
static int g_m15_pres_slot;
static int g_m15_audio_slot;
static int g_m15_mon_slot;
static int g_m15_input_slot;
static int g_m15_sched_slot;

static int b04_sw_file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) return 0;
    fclose(f);
    return 1;
}

/* Marker files pick the swapchain size; the default is "prefer 576p". */
static void b04_sw_fb_mode_load(void)
{
    if (b04_sw_file_exists("sdmc:/muramasa/b04-fb720.txt")) {
        g_sw_fb_want_576 = 0;
        g_sw_fb_mode_src = "b04-fb720.txt";
    } else if (b04_sw_file_exists("sdmc:/muramasa/b04-fb576.txt")) {
        g_sw_fb_want_576 = 1;
        g_sw_fb_mode_src = "b04-fb576.txt";
    } else {
        g_sw_fb_want_576 = 1;
        g_sw_fb_mode_src = "auto";
    }
}

static int b04_sw_fb_create(int w, int h)
{
    Result rc = framebufferCreate(&g_sw_fb, nwindowGetDefault(), (u32)w, (u32)h,
                                 PIXEL_FORMAT_RGBA_8888, 2);
    if (R_FAILED(rc)) {
        fprintf(stderr, "SWITCH_FB_MODE try=%dx%d create_rc=0x%08x\n",
                w, h, (unsigned)rc);
        return 0;
    }
    rc = framebufferMakeLinear(&g_sw_fb);
    if (R_FAILED(rc)) {
        fprintf(stderr, "SWITCH_FB_MODE try=%dx%d linear_rc=0x%08x\n",
                w, h, (unsigned)rc);
        framebufferClose(&g_sw_fb);
        return 0;
    }
    g_sw_fb_w = w;
    g_sw_fb_h = h;
    return 1;
}

static void b04_sw_fb_ensure(void)
{
    if (g_sw_fb_ready || g_sw_fb_failed) return;
    {
        NWindow *win = nwindowGetDefault();
        if (!win) { g_sw_fb_failed = 1; return; }
        b04_sw_fb_mode_load();
        g_sw_fb_direct = 0;
        if (g_sw_fb_want_576) {
            /* The guest is 1024x576: a swapchain of the same size lets the
             * display pipeline do the stretch in hardware. */
            if (b04_sw_fb_create(B04_SW_FB_NATIVE_W, B04_SW_FB_NATIVE_H)) {
                g_sw_fb_direct = 1;
            }
        }
        if (!g_sw_fb_direct) {
            if (!b04_sw_fb_create(B04_SW_FB_LEGACY_W, B04_SW_FB_LEGACY_H)) {
                g_sw_fb_failed = 1;
                fprintf(stderr, "SWITCH_FB_MODE failed src=%s\n", g_sw_fb_mode_src);
                return;
            }
        }
        g_sw_fb_ready = 1;
        /* One milestone line with the resolved mode, the source of the
         * decision and the direct flag: every later present line can be read
         * against it. */
        fprintf(stderr,
                "SWITCH_FB_MODE src=%s swapchain=%dx%d direct=%d want576=%d\n",
                g_sw_fb_mode_src, g_sw_fb_w, g_sw_fb_h, g_sw_fb_direct,
                g_sw_fb_want_576);
        fflush(stderr);
    }
}

/* PLANB-50 B3a: defined with the presenter below; the boot overlay uses them
 * (try-lock only) to stay out of the presenter's way. */
static int b04_sw_present_trylock(void);
static void b04_sw_present_unlock(void);

/* 5x7 bitmap font, one byte per column, bit 0 = top row.  Covers 0x20..0x5F;
 * the renderer folds lowercase to uppercase, which is all the overlay needs. */
static const uint8_t g_sw_font5x7[64][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /*   */ {0x00,0x00,0x5F,0x00,0x00}, /* ! */
    {0x00,0x07,0x00,0x07,0x00}, /* " */ {0x14,0x7F,0x14,0x7F,0x14}, /* # */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* $ */ {0x23,0x13,0x08,0x64,0x62}, /* % */
    {0x36,0x49,0x55,0x22,0x50}, /* & */ {0x00,0x05,0x03,0x00,0x00}, /* ' */
    {0x00,0x1C,0x22,0x41,0x00}, /* ( */ {0x00,0x41,0x22,0x1C,0x00}, /* ) */
    {0x14,0x08,0x3E,0x08,0x14}, /* * */ {0x08,0x08,0x3E,0x08,0x08}, /* + */
    {0x00,0x50,0x30,0x00,0x00}, /* , */ {0x08,0x08,0x08,0x08,0x08}, /* - */
    {0x00,0x60,0x60,0x00,0x00}, /* . */ {0x20,0x10,0x08,0x04,0x02}, /* / */
    {0x3E,0x51,0x49,0x45,0x3E}, /* 0 */ {0x00,0x42,0x7F,0x40,0x00}, /* 1 */
    {0x42,0x61,0x51,0x49,0x46}, /* 2 */ {0x21,0x41,0x45,0x4B,0x31}, /* 3 */
    {0x18,0x14,0x12,0x7F,0x10}, /* 4 */ {0x27,0x45,0x45,0x45,0x39}, /* 5 */
    {0x3C,0x4A,0x49,0x49,0x30}, /* 6 */ {0x01,0x71,0x09,0x05,0x03}, /* 7 */
    {0x36,0x49,0x49,0x49,0x36}, /* 8 */ {0x06,0x49,0x49,0x29,0x1E}, /* 9 */
    {0x00,0x36,0x36,0x00,0x00}, /* : */ {0x00,0x56,0x36,0x00,0x00}, /* ; */
    {0x08,0x14,0x22,0x41,0x00}, /* < */ {0x14,0x14,0x14,0x14,0x14}, /* = */
    {0x00,0x41,0x22,0x14,0x08}, /* > */ {0x02,0x01,0x51,0x09,0x06}, /* ? */
    {0x32,0x49,0x79,0x41,0x3E}, /* @ */ {0x7E,0x11,0x11,0x11,0x7E}, /* A */
    {0x7F,0x49,0x49,0x49,0x36}, /* B */ {0x3E,0x41,0x41,0x41,0x22}, /* C */
    {0x7F,0x41,0x41,0x22,0x1C}, /* D */ {0x7F,0x49,0x49,0x49,0x41}, /* E */
    {0x7F,0x09,0x09,0x09,0x01}, /* F */ {0x3E,0x41,0x49,0x49,0x7A}, /* G */
    {0x7F,0x08,0x08,0x08,0x7F}, /* H */ {0x00,0x41,0x7F,0x41,0x00}, /* I */
    {0x20,0x40,0x41,0x3F,0x01}, /* J */ {0x7F,0x08,0x14,0x22,0x41}, /* K */
    {0x7F,0x40,0x40,0x40,0x40}, /* L */ {0x7F,0x02,0x0C,0x02,0x7F}, /* M */
    {0x7F,0x04,0x08,0x10,0x7F}, /* N */ {0x3E,0x41,0x41,0x41,0x3E}, /* O */
    {0x7F,0x09,0x09,0x09,0x06}, /* P */ {0x3E,0x41,0x51,0x21,0x5E}, /* Q */
    {0x7F,0x09,0x19,0x29,0x46}, /* R */ {0x46,0x49,0x49,0x49,0x31}, /* S */
    {0x01,0x01,0x7F,0x01,0x01}, /* T */ {0x3F,0x40,0x40,0x40,0x3F}, /* U */
    {0x1F,0x20,0x40,0x20,0x1F}, /* V */ {0x3F,0x40,0x38,0x40,0x3F}, /* W */
    {0x63,0x14,0x08,0x14,0x63}, /* X */ {0x07,0x08,0x70,0x08,0x07}, /* Y */
    {0x61,0x51,0x49,0x45,0x43}, /* Z */ {0x00,0x7F,0x41,0x41,0x00}, /* [ */
    {0x02,0x04,0x08,0x10,0x20}, /* \ */ {0x00,0x41,0x41,0x7F,0x00}, /* ] */
    {0x04,0x02,0x01,0x02,0x04}, /* ^ */ {0x40,0x40,0x40,0x40,0x40}, /* _ */
};

/* RGBA8888 little-endian: R in the low byte, exactly like the frame copy. */
#define B04_SW_RGBA(r, g, b) ((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) | 0xFF000000u)

/* PLANB-55 M4: every overlay primitive clips against the framebuffer it was
 * handed.  Before this the boot overlay assumed a 1280x720 swapchain, so on a
 * 1024x576 buffer it wrote 256 pixels past the end of each row and 144 rows
 * past the end of the buffer.  The width/height are explicit parameters now,
 * which also makes the same primitives usable from the 576p presenter. */
static void b04_sw_ovl_fill(uint32_t *dst, uint32_t stride_px,
                            int fb_w, int fb_h,
                            int x0, int y0, int w, int h, uint32_t color)
{
    int x1 = x0 + w;
    int y1 = y0 + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > fb_w) x1 = fb_w;
    if (y1 > fb_h) y1 = fb_h;
    for (int y = y0; y < y1; ++y) {
        uint32_t *row = dst + (size_t)y * stride_px;
        for (int x = x0; x < x1; ++x) row[x] = color;
    }
}

static int b04_sw_ovl_text_width(const char *s, int scale)
{
    size_t n = (s != NULL) ? strlen(s) : 0u;
    return (int)(n * 6u * (size_t)scale);
}

static void b04_sw_ovl_text(uint32_t *dst, uint32_t stride_px,
                            int fb_w, int fb_h, int x, int y,
                            const char *s, uint32_t color, int scale)
{
    for (; s != NULL && *s != 0; ++s) {
        unsigned c = (unsigned char)*s;
        const uint8_t *glyph;
        if (c >= 'a' && c <= 'z') c = c - 'a' + 'A';
        if (c < 0x20u || c > 0x5Fu) c = '?';
        glyph = g_sw_font5x7[c - 0x20u];
        for (int col = 0; col < 5; ++col) {
            uint8_t bits = glyph[col];
            for (int row = 0; row < 7; ++row) {
                if ((bits & (1u << row)) != 0u) {
                    b04_sw_ovl_fill(dst, stride_px, fb_w, fb_h,
                                    x + col * scale, y + row * scale,
                                    scale, scale, color);
                }
            }
        }
        x += 6 * scale;
        if (x >= fb_w) return;
    }
}

/* Paints the loading screen.  Runs on the supervisor thread only, and only
 * while the game does not own the framebuffer. */
#ifdef B04_EMBED_BOOT_SPLASH
#include "boot_splash_jpg.h"
#endif
extern unsigned char *stbi_load_from_memory(unsigned char const *buffer, int len,
                                            int *x, int *y,
                                            int *channels_in_file,
                                            int desired_channels);
extern void stbi_image_free(void *retval_from_stbi_load);
static uint32_t *g_sw_splash_rgba;
static int g_sw_splash_w, g_sw_splash_h, g_sw_splash_tried;
static void b04_sw_splash_free(void)
{
    if (g_sw_splash_rgba != NULL) {
        stbi_image_free(g_sw_splash_rgba);
        g_sw_splash_rgba = NULL;
    }
}
static void b04_sw_splash_try_load(void)
{
    int sw = 0, sh = 0, sc = 0;
    if (g_sw_splash_tried) return;
    g_sw_splash_tried = 1;
    /* 1. Prefer user-provided sdmc:/muramasa/boot_splash.jpg if present */
    {
        FILE *f = fopen("sdmc:/muramasa/boot_splash.jpg", "rb");
        if (f != NULL) {
            if (fseek(f, 0, SEEK_END) == 0) {
                long sz = ftell(f);
                if (sz > 0 && sz <= 4 * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0) {
                    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
                    if (buf != NULL) {
                        if (fread(buf, 1u, (size_t)sz, f) == (size_t)sz) {
                            g_sw_splash_rgba = (uint32_t *)stbi_load_from_memory(
                                buf, (int)sz, &sw, &sh, &sc, 4);
                        }
                        free(buf);
                    }
                }
            }
            fclose(f);
        }
    }
#ifdef B04_EMBED_BOOT_SPLASH
    /* 2. Fall back to compile-time embedded 1280x720 JPEG splash */
    if (g_sw_splash_rgba == NULL) {
        g_sw_splash_rgba = (uint32_t *)stbi_load_from_memory(
            b04_boot_splash_jpg, (int)b04_boot_splash_jpg_len,
            &sw, &sh, &sc, 4);
    }
#endif
    if (g_sw_splash_rgba != NULL && sw > 0 && sh > 0) {
        g_sw_splash_w = sw;
        g_sw_splash_h = sh;
    } else {
        b04_sw_splash_free();
    }
}

static unsigned g_sw_ovl_draws;
static void b04_sw_ovl_draw(unsigned tick, uint64_t elapsed_ms)
{
    uint32_t stride = 0u;
    uint32_t *dst;
    char status[512];
    uint64_t entry_ms = g_sw_entry_ms ? g_sw_entry_ms : g_sw_boot_ms;
    uint64_t since_entry = b04_sw_now_ms() > entry_ms
                               ? b04_sw_now_ms() - entry_ms : 0u;
    (void)elapsed_ms;
    const uint32_t bg = B04_SW_RGBA(0x12, 0x14, 0x1A);
    const uint32_t fg = B04_SW_RGBA(0xD8, 0xE4, 0xF0);
    const uint32_t dim = B04_SW_RGBA(0x76, 0x86, 0x9A);
    const uint32_t accent = B04_SW_RGBA(0x4C, 0xC2, 0xF0);
    const uint32_t track = B04_SW_RGBA(0x22, 0x2A, 0x36);
    int n, y;
    unsigned pos;

    if (g_sw_fb_game_owns || g_sw_fb_failed) { b04_sw_splash_free(); return; }
#ifdef B04_GPU
    if (!sw_gpu && !g_sw_fb_ready) return;
#else
    if (!g_sw_fb_ready) return;
#endif
    /* PLANB-50 B3a: the host presenter owns framebufferBegin/End.  A boot
     * overlay tick that arrives while the presenter is blitting is simply
     * skipped: blocking here (as the pre-B3a code did) is what let a display
     * stall wedge a thread, and a 300 ms overlay tick loses nothing. */
    if (!b04_sw_present_trylock()) return;
#ifdef B04_GPU
    if (sw_gpu) { dst=sw_overlay; stride=1280*4; }
    else
#endif
    dst = (uint32_t *)framebufferBegin(&g_sw_fb, &stride);
    if (dst == NULL) { b04_sw_present_unlock(); return; }
    if (g_sw_fb_game_owns) {   /* lost the race with the first real frame */
#ifdef B04_GPU
        if (!sw_gpu)
#endif
        framebufferEnd(&g_sw_fb);
        b04_sw_present_unlock();
        return;
    }
    {
        uint32_t stride_px = stride / 4u;
        int fb_w = g_sw_fb_w, fb_h = g_sw_fb_h;
        int title_scale = (fb_w >= B04_SW_FB_LEGACY_W) ? 4 : 3;
        int bar_x = 80;
        int bar_w = fb_w - 2 * bar_x;
        int status_y = 320;
        b04_sw_splash_try_load();
        if (g_sw_splash_rgba != NULL && g_sw_splash_w > 0 && g_sw_splash_h > 0) {
            int copy_w = (fb_w < g_sw_splash_w) ? fb_w : g_sw_splash_w;
            int copy_h = (fb_h < g_sw_splash_h) ? fb_h : g_sw_splash_h;
            int row;
            for (row = 0; row < copy_h; ++row) {
                memcpy(dst + (size_t)row * stride_px,
                       g_sw_splash_rgba + (size_t)row * (size_t)g_sw_splash_w,
                       (size_t)copy_w * 4u);
            }
            /* Animate the 12 crimson segments in the bottom-right LOADING bar */
            {
                const uint32_t seg_on = B04_SW_RGBA(0xB8, 0x24, 0x22);
                const uint32_t seg_hi = B04_SW_RGBA(0xE8, 0x42, 0x38);
                const uint32_t seg_off = B04_SW_RGBA(0x28, 0x12, 0x16);
                unsigned active = 1u + (tick % 12u);
                unsigned sidx;
                for (sidx = 0u; sidx < 12u; ++sidx) {
                    int sx = 1021 + (int)sidx * 17;
                    uint32_t col = (sidx + 1u == active) ? seg_hi
                                 : (sidx < active) ? seg_on : seg_off;
                    b04_sw_ovl_fill(dst, stride_px, fb_w, fb_h, sx, 669, 13, 9, col);
                }
            }
            /* Subtle build & boot timer in bottom-left */
            {
                char tag[64];
                const uint32_t warm = B04_SW_RGBA(0xC8, 0xA8, 0x78);
                snprintf(tag, sizeof(tag), "AR54  BOOT %u.%uS",
                         (unsigned)(since_entry / 1000u),
                         (unsigned)((since_entry % 1000u) / 100u));
                b04_sw_ovl_text(dst, stride_px, fb_w, fb_h, 24, fb_h - 32, tag, warm, 2);
            }
        } else {
        b04_sw_ovl_fill(dst, stride_px, fb_w, fb_h, 0, 0, fb_w, fb_h, bg);
        b04_sw_ovl_text(dst, stride_px, fb_w, fb_h, 80, 96,
                        "MURAMASA SWITCH PORT", fg, title_scale);
        b04_sw_ovl_text(dst, stride_px, fb_w, fb_h, 80, 156, "LOADING...", accent, 3);
        {
            char when[64];
            int wtext;
            snprintf(when, sizeof(when), "BOOT %u.%03u S",
                     (unsigned)(since_entry / 1000u), (unsigned)(since_entry % 1000u));
            wtext = b04_sw_ovl_text_width(when, 3);
            b04_sw_ovl_text(dst, stride_px, fb_w, fb_h, fb_w - 80 - wtext, 156,
                            when, dim, 3);
        }
        b04_sw_ovl_text(dst, stride_px, fb_w, fb_h, 80, 200, "BUILD " B04_BUILD_ID, dim, 2);
        /* Indeterminate bar: a moving 1/5 segment, so it animates without
         * guessing how long the boot will take. */
        b04_sw_ovl_fill(dst, stride_px, fb_w, fb_h, bar_x, 236, bar_w, 18, track);
        {
            unsigned seg = (unsigned)bar_w / 5u;
            pos = (unsigned)((tick * 14u) % ((unsigned)bar_w + seg));
            if (pos < (unsigned)bar_w) {
                unsigned w = seg;
                if (pos + w > (unsigned)bar_w) w = (unsigned)bar_w - pos;
                b04_sw_ovl_fill(dst, stride_px, fb_w, fb_h, bar_x + (int)pos, 236,
                                (int)w, 18, accent);
            }
        }
        n = b04_boot_status_format(status, sizeof(status));
        y = status_y;
        if (n > 0) {
            char *line = status;
            char *nl;
            do {
                nl = strchr(line, '\n');
                if (nl != NULL) *nl = 0;
                b04_sw_ovl_text(dst, stride_px, fb_w, fb_h, 80, y, line, dim, 2);
                y += 34;
                if (nl == NULL) break;
                line = nl + 1;
            } while (*line != 0 && y < fb_h - 80);
        }
        b04_sw_ovl_text(dst, stride_px, fb_w, fb_h, 80, fb_h - 60,
                        "+ EXITS    A CLICK    B BACK    Y RETURN", dim, 2);
        }
    }
#ifdef B04_GPU
    if (sw_gpu) b04_gpu_publish((const uint8_t *)dst,1280,720,stride,true,0u,0u);
    else
#endif
    framebufferEnd(&g_sw_fb);
    b04_sw_present_unlock();
    /* PLANB-49 T8 evidence: the first overlay paint is the proof that the
     * display was up and ours before the engine produced any frame. */
    if (g_sw_ovl_draws++ == 0u) {
        fprintf(stderr, "SWITCH_OVERLAY first_draw tick=%u t_ms=%" PRIu64 " ready=%d\n",
                tick, elapsed_ms, g_sw_fb_ready);
    }
}

/* --- Dual-target input: libnx pad drives the shared guest input state --- */
static PadState g_sw_pad;
static int g_sw_pad_ready = 0;
static int g_sw_touch_ready = 0;
static volatile int32_t g_sw_cursor_x = 512;
static volatile int32_t g_sw_cursor_y = 288;
static volatile uint64_t g_sw_cursor_moved_ms = 0u;
static uint64_t g_sw_pad_prev = 0u;
static uint64_t g_sw_pad_style = 0u;
#define B04_SW_GUEST_W 1024
#define B04_SW_GUEST_H 576
#define B04_SW_TOUCH_W 1280
#define B04_SW_TOUCH_H 720
#define B04_SW_STICK_RANGE 32767
/* Deadzone as a fraction of the full stick range (~15%). */
#define B04_SW_STICK_DEADZONE 5000
/* Pixels per frame at full deflection (~540 px/s at 60 Hz), plus a signed
 * quadratic response so small deflections are pixel-precise. */
#define B04_SW_STICK_SPEED_NUM 9
#define B04_SW_DPAD_STEP 4
/* The visible cursor hides after this long without stick/touch input, so it
 * never sits on top of the text while reading a scene; the initial state is
 * hidden too, giving pure button-only play (A = Return) until the player
 * moves the left stick or touches the screen. */
#define B04_SW_CURSOR_IDLE_MS 3000u

/* Virtual-key codes used by the guest.  Declared locally because the ARM64
 * build must not include <windows.h>. */
#define B04_VK_LBUTTON 0x01u
#define B04_VK_RBUTTON 0x02u
#define B04_VK_RETURN 0x0Du
#define B04_VK_SHIFT  0x10u
#define B04_VK_CONTROL 0x11u
#define B04_VK_ESCAPE 0x1Bu
#define B04_VK_SPACE  0x20u
#define B04_VK_PRIOR  0x21u
#define B04_VK_NEXT   0x22u
#define B04_VK_END    0x23u
#define B04_VK_HOME   0x24u
#define B04_VK_LEFT   0x25u
#define B04_VK_UP     0x26u
#define B04_VK_RIGHT  0x27u
#define B04_VK_DOWN   0x28u

/* PLANB-55 M1: libnx requires padConfigureInput/hidInitializeTouchScreen on a
 * thread that runs before any sampler.  main() calls this once, on the main
 * thread, before the presenter/audio/monitor/input threads are created; the
 * 60 Hz sampler then only calls padUpdate/hidGetTouchScreenStates, which are
 * safe on any single host thread. */
static uint64_t b04_sw_now_ms(void);   /* defined with the boot stages below */
static void b04_sw_input_init(void)
{
    if (g_sw_pad_ready) return;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_sw_pad);
    g_sw_pad_ready = 1;
    hidInitializeTouchScreen();
    g_sw_touch_ready = 1;
    /* Start with the virtual cursor hidden (g_sw_cursor_moved_ms == 0): a
     * button-only player lands in Return mode until the stick or touchscreen
     * is used, which auto-shows the cursor for B04_SW_CURSOR_IDLE_MS. */
    g_sw_cursor_moved_ms = 0u;
}

static int b04_sw_cursor_visible_at(uint64_t now)
{
    return g_sw_cursor_moved_ms != 0u &&
           (now - g_sw_cursor_moved_ms) < B04_SW_CURSOR_IDLE_MS;
}

/* Kept as a no-op wrapper for the sampler; the real work happens on the main
 * thread so no worker ever races padConfigureInput. */
static void b04_sw_pad_ensure(void)
{
    if (!g_sw_pad_ready) b04_sw_input_init();
}

static int32_t b04_sw_clamp_x(int32_t v)
{
    if (v < 0) return 0;
    if (v > B04_SW_GUEST_W - 1) return B04_SW_GUEST_W - 1;
    return v;
}

static int32_t b04_sw_clamp_y(int32_t v)
{
    if (v < 0) return 0;
    if (v > B04_SW_GUEST_H - 1) return B04_SW_GUEST_H - 1;
    return v;
}

static void b04_sw_move_cursor(int32_t dx, int32_t dy)
{
    int32_t nx = b04_sw_clamp_x(g_sw_cursor_x + dx);
    int32_t ny = b04_sw_clamp_y(g_sw_cursor_y + dy);
    if (nx == g_sw_cursor_x && ny == g_sw_cursor_y) return;
    g_sw_cursor_x = nx;
    g_sw_cursor_y = ny;
    b04_input_set_cursor(g_sw_cursor_x, g_sw_cursor_y);
}

/* One axis of the analog stick: deadzone plus a quadratic response, so a small
 * deflection gives a 1 px nudge for fine menu work and a full deflection
 * crosses the 1024x576 screen in well under a second. */
static int32_t b04_sw_stick_axis(int32_t raw)
{
    int32_t sign;
    int32_t amag;
    int32_t span;
    int32_t delta;
    if (raw > B04_SW_STICK_DEADZONE) {
        sign = 1;
        amag = raw - B04_SW_STICK_DEADZONE;
    } else if (raw < -B04_SW_STICK_DEADZONE) {
        sign = -1;
        amag = -raw - B04_SW_STICK_DEADZONE;
    } else {
        return 0;
    }
    span = B04_SW_STICK_RANGE - B04_SW_STICK_DEADZONE;
    delta = (int32_t)(((int64_t)amag * (int64_t)amag) / (int64_t)span);
    delta = (int32_t)(((int64_t)delta * (int64_t)B04_SW_STICK_SPEED_NUM) / (int64_t)span);
    if (delta == 0) delta = 1;
    return sign * delta;
}

/* PLANB-55 M1: one authoritative sampler.
 *
 * Before 55 the guest's GetMessageA pump and the monitor thread both sampled
 * the pad, serialised by a libnx Mutex; on real hardware that lost edges and
 * could park a thread inside svcArbitrateLock.  Now exactly one host thread
 * samples pad + touch at ~60 Hz, and the shared edge state is protected by an
 * atomic spinlock: a lost wakeup is impossible because the acquirer tests the
 * word itself.  The guest pump only runs the scripted auto-advance. */
static volatile int g_sw_pad_spin;
static void b04_sw_pad_lock(void)
{
    while (__atomic_exchange_n(&g_sw_pad_spin, 1, __ATOMIC_ACQUIRE) != 0) {
        while (__atomic_load_n(&g_sw_pad_spin, __ATOMIC_RELAXED) != 0) {
            __asm__ __volatile__("yield" ::: "memory");
        }
    }
}
static void b04_sw_pad_unlock(void)
{
    __atomic_store_n(&g_sw_pad_spin, 0, __ATOMIC_RELEASE);
}

/* Small bit mask for PAD_TRACE: which window messages this sample posted. */
#define B04_PAD_POST_MOVE 0x0200u
#define B04_PAD_POST_LDOWN 0x0201u
#define B04_PAD_POST_LUP 0x0202u
#define B04_PAD_POST_RDOWN 0x0204u
#define B04_PAD_POST_RUP 0x0205u
#define B04_PAD_POST_KEYDOWN 0x0100u
#define B04_PAD_POST_KEYUP 0x0101u

static void b04_sw_pad_sample(void)
{
    static int a_down, b_down;
    static uint32_t vk_held;
    static int touch_down;
    static int32_t touch_x = 512, touch_y = 288;
    uint32_t posted = 0u;
    uint64_t now;
    b04_sw_pad_ensure();
    padUpdate(&g_sw_pad);
    if (g_sw_pad_style == 0u) g_sw_pad_style = padGetStyleSet(&g_sw_pad);
    uint64_t down = padGetButtons(&g_sw_pad);
    uint64_t pressed = down & ~g_sw_pad_prev;
    uint64_t released = g_sw_pad_prev & ~down;
    g_sw_pad_prev = down;
    now = b04_sw_now_ms();

    HidAnalogStickState stick = padGetStickPos(&g_sw_pad, 0);
    {
        int32_t dx = b04_sw_stick_axis((int32_t)stick.x);
        int32_t dy = b04_sw_stick_axis((int32_t)stick.y);
        if (dx != 0 || dy != 0) {
            /* Screen Y grows downward, stick Y grows upward. */
            b04_sw_move_cursor(dx, -dy);
            g_sw_cursor_moved_ms = now;
            posted |= B04_PAD_POST_MOVE;
        }
    }

    /* D-pad:
     *   - On Title Menu (scene==1): edge-triggered snap across the 6 exact
     *     vertical-column menu buttons (left->right: 结束, 特别附加, 设定,
     *     电光记录盘, 从最初开始[default], 从中断处开始) + A clicks.
     *   - On Save/Load (scene==2): edge-triggered snap across the 4x5 slot
     *     grid + right-side control column (前页, 次页, 删除, 退出) + A clicks.
     *   - On all other screens: native arrow keys + gentle 4 px/tick cursor
     *     nudge. */
    {
        static uint32_t dpad_held;
        static int title_idx = -1;
        static int sl_col = 3, sl_row = 0, sl_init = 0;
        static int last_scene = -1;
        static const int32_t title_pts[6][2] = {
            {180, 200}, /* 0: 结束 */
            {240, 200}, /* 1: 打开特别附加目录 */
            {300, 200}, /* 2: 打开设定画面 */
            {720, 200}, /* 3: 打开电光记录盘 (LOAD) */
            {780, 200}, /* 4: 从最初开始 (NEW GAME, default) */
            {840, 200}  /* 5: 从中断处开始 (CONTINUE) */
        };
        static const int32_t sl_cols[5] = {110, 295, 485, 675, 815};
        static const int32_t sl_rows[5] = {78, 178, 278, 378, 478};
        static const int32_t sl_ctrl_rows[4] = {78, 178, 265, 355};
        static const uint32_t dpad_vk[4] = {
            B04_VK_UP, B04_VK_DOWN, B04_VK_LEFT, B04_VK_RIGHT
        };
        int scene = b04_ui_scene_mode();
        if (scene != last_scene) {
            last_scene = scene;
            if (scene == 1) title_idx = -1;
            if (scene == 2) { sl_col = 3; sl_row = 0; sl_init = 0; }
        }
        uint32_t want = 0u;
        if ((down & HidNpadButton_Up) != 0)    want |= 1u << 0;
        if ((down & HidNpadButton_Down) != 0)  want |= 1u << 1;
        if ((down & HidNpadButton_Left) != 0)  want |= 1u << 2;
        if ((down & HidNpadButton_Right) != 0) want |= 1u << 3;
        uint32_t edge = want & ~dpad_held;
        if (scene == 1) {
            if (edge != 0u) {
                if (title_idx < 0) {
                    title_idx = 4; /* 从最初开始 */
                } else if ((edge & ((1u << 2) | (1u << 0))) != 0u) {
                    title_idx = (title_idx + 5) % 6;
                } else if ((edge & ((1u << 3) | (1u << 1))) != 0u) {
                    title_idx = (title_idx + 1) % 6;
                }
                b04_sw_move_cursor(title_pts[title_idx][0] - g_sw_cursor_x,
                                   title_pts[title_idx][1] - g_sw_cursor_y);
                g_sw_cursor_moved_ms = now;
                posted |= B04_PAD_POST_MOVE;
            }
        } else if (scene == 2) {
            if (edge != 0u) {
                if (!sl_init) {
                    sl_init = 1;
                    sl_col = 3;
                    sl_row = 0;
                } else {
                    if ((edge & (1u << 2)) != 0u) sl_col = (sl_col + 4) % 5;
                    if ((edge & (1u << 3)) != 0u) sl_col = (sl_col + 1) % 5;
                    int max_r = (sl_col == 4) ? 4 : 5;
                    if ((edge & (1u << 0)) != 0u) sl_row = (sl_row + max_r - 1) % max_r;
                    if ((edge & (1u << 1)) != 0u) sl_row = (sl_row + 1) % max_r;
                    if (sl_col == 4 && sl_row > 3) sl_row = 3;
                }
                int32_t tx = sl_cols[sl_col];
                int32_t ty = (sl_col == 4) ? sl_ctrl_rows[sl_row] : sl_rows[sl_row];
                b04_sw_move_cursor(tx - g_sw_cursor_x, ty - g_sw_cursor_y);
                g_sw_cursor_moved_ms = now;
                posted |= B04_PAD_POST_MOVE;
            }
        } else {
            int32_t ddx = 0, ddy = 0;
            if ((want & (1u << 0)) != 0u) ddy -= B04_SW_DPAD_STEP;
            if ((want & (1u << 1)) != 0u) ddy += B04_SW_DPAD_STEP;
            if ((want & (1u << 2)) != 0u) ddx -= B04_SW_DPAD_STEP;
            if ((want & (1u << 3)) != 0u) ddx += B04_SW_DPAD_STEP;
            if (ddx != 0 || ddy != 0) {
                b04_sw_move_cursor(ddx, ddy);
                g_sw_cursor_moved_ms = now;
                posted |= B04_PAD_POST_MOVE;
            }
        }
        for (unsigned i = 0; i < 4u; ++i) {
            uint32_t bit = 1u << i;
            if ((want & bit) != 0u && (dpad_held & bit) == 0u) {
                dpad_held |= bit;
                if (scene == 0) {
                    b04_input_key(dpad_vk[i], 1);
                    posted |= B04_PAD_POST_KEYDOWN;
                }
            } else if ((want & bit) == 0u && (dpad_held & bit) != 0u) {
                dpad_held &= ~bit;
                if (scene == 0) {
                    b04_input_key(dpad_vk[i], 0);
                    posted |= B04_PAD_POST_KEYUP;
                }
            }
        }
    }

    /* A is context sensitive: while the cursor is visible (the player moved
     * the left stick or touched the screen recently), A is a left click at
     * that cursor for mouse-driven menus/hit-testing.  While the cursor is
     * hidden (pure button mode) A sends VK_RETURN, which the engine's
     * WM_KEYDOWN handler maps to confirm/advance without moving the mouse. */
    if ((down & HidNpadButton_A) != 0) {
        if (!a_down) {
            if (b04_sw_cursor_visible_at(now)) {
                a_down = 1;
                b04_input_mouse_button(0, 1, g_sw_cursor_x, g_sw_cursor_y);
                posted |= B04_PAD_POST_LDOWN;
            } else {
                a_down = 2;
                b04_input_key(B04_VK_RETURN, 1);
                posted |= B04_PAD_POST_KEYDOWN;
            }
        }
    } else if (a_down) {
        int mode = a_down;
        a_down = 0;
        if (mode == 1) {
            b04_input_mouse_button(0, 0, g_sw_cursor_x, g_sw_cursor_y);
            posted |= B04_PAD_POST_LUP;
        } else {
            b04_input_key(B04_VK_RETURN, 0);
            posted |= B04_PAD_POST_KEYUP;
        }
    }

    /* B = right click only (WM_RBUTTONDOWN/UP): opens the right-click menu
     * and cancels inside submenus; never paired with Escape so one press
     * cannot open and close the menu back-to-back. */
    if ((down & HidNpadButton_B) != 0) {
        if (!b_down) {
            b_down = 1;
            b04_input_mouse_button(1, 1, g_sw_cursor_x, g_sw_cursor_y);
            posted |= B04_PAD_POST_RDOWN;
        }
    } else if (b_down) {
        b_down = 0;
        b04_input_mouse_button(1, 0, g_sw_cursor_x, g_sw_cursor_y);
        b04_ui_scene_pop_saveload();
        posted |= B04_PAD_POST_RUP;
    }

    /* Shoulder / face shortcuts (each maps to one real virtual key; the
     * engine handles all of them in its WM_KEYDOWN switch at 0x46BA20):
     *   X  = Escape   (quick/system menu)      Y  = Space (hide/show text)
     *   L/ZL = PageUp (backlog/history)        R/ZR = Ctrl (skip while held)
     *   Plus = Return (confirm/advance)        Minus = Escape, StickR = Space
     * No key is also sent as a mouse button, so one press is one action. */
    {
        uint32_t want = 0u;
        if ((down & HidNpadButton_X) != 0) want |= 1u << 0;
        if ((down & HidNpadButton_Y) != 0) want |= 1u << 1;
        if ((down & (HidNpadButton_L | HidNpadButton_ZL)) != 0) want |= 1u << 2;
        if ((down & (HidNpadButton_R | HidNpadButton_ZR)) != 0) want |= 1u << 3;
        if ((down & HidNpadButton_Plus) != 0) want |= 1u << 4;
        if ((down & HidNpadButton_Minus) != 0) want |= 1u << 5;
        if ((down & HidNpadButton_StickR) != 0) want |= 1u << 6;
        static const uint32_t vk_map[7] = {
            B04_VK_ESCAPE, B04_VK_SPACE, B04_VK_PRIOR, B04_VK_CONTROL,
            B04_VK_RETURN, B04_VK_ESCAPE, B04_VK_SPACE
        };
        for (unsigned i = 0; i < 7u; ++i) {
            uint32_t bit = 1u << i;
            if ((want & bit) != 0u && (vk_held & bit) == 0u) {
                vk_held |= bit;
                b04_input_key(vk_map[i], 1);
                posted |= B04_PAD_POST_KEYDOWN;
            } else if ((want & bit) == 0u && (vk_held & bit) != 0u) {
                vk_held &= ~bit;
                b04_input_key(vk_map[i], 0);
                posted |= B04_PAD_POST_KEYUP;
            }
        }
    }

    /* Native Switch touchscreen: the panel reports 1280x720, the guest canvas
     * is 1024x576.  A touch is a real left press at that point, so the VN can
     * be advanced by tapping as well as by A/stick. */
    if (g_sw_touch_ready) {
        HidTouchScreenState ts;
        memset(&ts, 0, sizeof(ts));
        hidGetTouchScreenStates(&ts, 1);
        if (ts.count > 0) {
            int32_t tx = (int32_t)(((uint64_t)ts.touches[0].x * B04_SW_GUEST_W) /
                                   B04_SW_TOUCH_W);
            int32_t ty = (int32_t)(((uint64_t)ts.touches[0].y * B04_SW_GUEST_H) /
                                   B04_SW_TOUCH_H);
            b04_sw_move_cursor(tx - g_sw_cursor_x, ty - g_sw_cursor_y);
            g_sw_cursor_moved_ms = now;
            touch_x = g_sw_cursor_x;
            touch_y = g_sw_cursor_y;
            posted |= B04_PAD_POST_MOVE;
            if (!touch_down) {
                touch_down = 1;
                b04_input_mouse_button(0, 1, touch_x, touch_y);
                posted |= B04_PAD_POST_LDOWN;
            }
        } else if (touch_down) {
            touch_down = 0;
            b04_input_mouse_button(0, 0, touch_x, touch_y);
            posted |= B04_PAD_POST_LUP;
        }
    }

    if (posted != 0u || pressed != 0u || released != 0u) {
        b04_input_pad_note(g_sw_pad_style, down, pressed,
                           g_sw_cursor_x, g_sw_cursor_y, touch_down, posted);
    }
    (void)released;

}

/* One sampler at a time: only the 60 Hz input thread calls this now. */
static void b04_sw_pad_poll(void)
{
    b04_sw_pad_lock();
    b04_sw_pad_sample();
#ifdef B04_GPU
    sw_publish_cursor();
#endif
    b04_sw_pad_unlock();
}

/* One clean authoritative 60 Hz sampler for pad + touch.  It runs above the
 * guest threads (0x21) so a busy lifted block cannot delay a button edge, and
 * sleeps 16 ms between samples. */
static Thread g_sw_input_thread;
static volatile int g_sw_input_stop = 0;
static u8 g_sw_input_stack[0x10000] __attribute__((aligned(0x1000)));

static void b04_sw_input_thread_fn(void *arg)
{
    (void)arg;
    b04_p2_host_thread();
    while (!g_sw_input_stop) {
        b04_sw_pad_poll();
        svcSleepThread(16000000ull);
    }
}

static void b04_sw_input_start(void)
{
    Result rc = threadCreate(&g_sw_input_thread, b04_sw_input_thread_fn, NULL,
                             g_sw_input_stack, sizeof(g_sw_input_stack), 0x21, -2);
    if (R_FAILED(rc)) {
        fprintf(stderr, "INPUT threadCreate failed rc=0x%08x\n", (unsigned)rc);
        return;
    }
    rc = threadStart(&g_sw_input_thread);
    if (R_FAILED(rc)) {
        fprintf(stderr, "INPUT threadStart failed rc=0x%08x\n", (unsigned)rc);
        threadClose(&g_sw_input_thread);
        return;
    }
    g_m15_input_slot = m15_register_thread(M15_ROLE_INPUT, 0,
                                           &g_sw_input_thread);
}

static void b04_sw_input_shutdown(void)
{
    g_sw_input_stop = 1;
    if (g_m15_input_slot != 0) {
        m15_unregister_thread(g_m15_input_slot);
        g_m15_input_slot = 0;
    }
    threadWaitForExit(&g_sw_input_thread);
    threadClose(&g_sw_input_thread);
}
/* One-line record of the whole controller mapping, printed once so a
 * console run documents what each button does and which style libnx reports. */
static void b04_sw_pad_report(void)
{
    fprintf(stderr, "SWITCH_PADMAP a=click_or_return b=rightclick dpad=arrows "
            "stick=cursor touch=tap x=escape y=space l=pageup r=ctrl plus=return "
            "minus=escape rstick=space "
            "style=%llx touch=%d connected=%d\n",
            (unsigned long long)g_sw_pad_style, g_sw_touch_ready,
            (g_sw_pad_ready && padIsConnected(&g_sw_pad)) ? 1 : 0);
    fflush(stderr);
}

/* PLANB-50 B3a: presentation runs on a host thread, never on a guest thread.
 *
 * Evidence that forced this: on Ryujinx 1.4.0 the START path
 * (0x44951C -> b04_frame_present2) and the frame thread (0x44B46A ->
 * b04_frame_present) both froze inside b04_trace_frame_event ->
 * b04_host_present_frame and executed no further lifted block, no host API
 * call and no poll iteration for the rest of the run (LIVE t3=0044951c frozen,
 * stg never advanced).  framebufferBegin/End are libnx kernel waits on the
 * display queue, and inside an emulator that queue is serviced by the
 * emulator's own renderer: a guest thread parked there is parked for good
 * whenever the host side stops draining buffers.  Nothing the guest computed
 * depends on that wait, so the fix is structural rather than a timeout: a
 * guest thread now only copies its finished surface into a staging buffer
 * (a try-lock plus a memcpy, no kernel call at all) and the *host* presenter
 * thread does framebufferBegin/End at its own pace.  Consequences: a stalled
 * display can no longer wedge the guest; framebufferBegin is entered by
 * exactly one thread by construction (the B2 re-entrancy abort becomes
 * impossible rather than merely avoided); and a guest frame that arrives while
 * the staging buffer is busy is dropped, which is what a 31 fps engine feeding
 * a 60 Hz panel does anyway.
 *
 * PLANB-55 M4: the single try-locked staging buffer is now a triple-buffered
 * lock-free ring.
 *
 * Why: the old hand-off had exactly one buffer, so the guest's memcpy and the
 * presenter's blit *always* contended.  While the presenter held the lock the
 * guest dropped its frame (`drops`), and while the guest copied, the presenter
 * skipped.  Both sides were on one mutex with a try-lock, which is safe but
 * makes one of them lose every single frame.
 *
 * The new contract keeps the "never block a guest thread" property and removes
 * the contention:
 *
 *   * 3 slots, each with an atomic state FREE -> WRITING -> READY -> READING
 *     -> FREE and its own monotonically increasing publish sequence `seq`;
 *   * the producer CAS-claims a FREE slot, copies pixels + metadata into it,
 *     then release-publishes READY with a seq it took from a global counter.
 *     If no slot is FREE the frame is dropped and `no_slot` is counted -- the
 *     guest never waits for the display, not even for a nanosecond;
 *   * the consumer (presenter) takes the *latest* READY slot by seq, CASes it
 *     READY -> READING (so the producer can never touch it), recycles any older
 *     superseded READY slot back to FREE (`overwritten`, the normal case for a
 *     31 fps engine and a 60 Hz presenter), blits, then returns it to FREE.
 *
 * No lock is shared between the two threads: each side only ever transitions
 * slots it owns, and READY is the only state both sides touch (and only with a
 * CAS).  `published` (guest frames), `submitted_unique` (distinct seqs shown),
 * `overwritten` (superseded READY slots) and `no_slot` (full ring) are reported
 * per 30 presents, so the hand-off is visible in the log rather than inferred. */
#define B04_SW_STAGE_MAX_W 1280u
#define B04_SW_STAGE_MAX_H 720u
#define B04_SW_STAGE_SLOTS 3u
enum {
    B04_SLOT_FREE = 0u,
    B04_SLOT_WRITING = 1u,
    B04_SLOT_READY = 2u,
    B04_SLOT_READING = 3u
};
typedef struct {
    _Atomic uint32_t state;
    _Atomic uint32_t seq;     /* publish sequence, valid while state != FREE */
    /* PLANB-M15-1: tick at which this frame became READY.  Written while the
     * slot is WRITING, read while READING, so the state machine above already
     * orders it; the presenter copies it into frames.csv as `publish`. */
    uint64_t pub_tick;
    /* PLANB-56 M12: the guest's own present ordinal (the number the probe's
     * frame counter and PRESENT_FRAME use).  `seq` above is the staging-ring
     * ordinal, which stops advancing when a frame is dropped; only the guest
     * ordinal lets the ring match a published row with the present that
     * eventually showed it. */
    uint32_t guest_seq;
    uint32_t w, h;
    uint8_t *px;
} B04StageSlot;
static uint8_t g_sw_stage_px[B04_SW_STAGE_SLOTS]
                            [B04_SW_STAGE_MAX_W * B04_SW_STAGE_MAX_H * 4u]
    __attribute__((aligned(64)));
static B04StageSlot g_sw_slots[B04_SW_STAGE_SLOTS] = {
    { B04_SLOT_FREE, 0u, 0ull, 0u, 0u, 0u, g_sw_stage_px[0] },
    { B04_SLOT_FREE, 0u, 0ull, 0u, 0u, 0u, g_sw_stage_px[1] },
    { B04_SLOT_FREE, 0u, 0ull, 0u, 0u, 0u, g_sw_stage_px[2] },
};
static _Atomic uint32_t g_sw_stage_pub_seq;    /* last seq handed out */
static volatile uint32_t g_sw_stage_published;     /* frames published */
static volatile uint32_t g_sw_stage_presents;      /* distinct seqs shown */
static volatile uint32_t g_sw_stage_overwritten;   /* superseded READY slots */
static volatile uint32_t g_sw_stage_no_slot;       /* guest frames dropped */
static volatile uint32_t g_sw_stage_bad;           /* frames too large */
static volatile uint32_t g_sw_disp_phase;      /* presenter step, see below */
/* PLANB-55 M4: the kernel's answer to "which core am I on", recorded by each
 * host thread so the 5 s evidence line can show the 3-core layout even though
 * the stderr copies below only reach the emulator's debug console. */
static volatile uint32_t g_sw_core_present = 0xFFFFFFFFu;
static volatile uint32_t g_sw_core_audio = 0xFFFFFFFFu;
static volatile uint32_t g_sw_core_mon = 0xFFFFFFFFu;

/* framebufferBegin/End is not re-entrant, and two host threads can want the
 * display (presenter + boot overlay).  The overlay only try-locks and skips a
 * tick, so it can never block the presenter. */
static volatile int g_sw_present_spin;
static unsigned g_sw_present_races;
static void b04_sw_present_lock(void)
{
    for (;;) {
        if (__atomic_exchange_n(&g_sw_present_spin, 1, __ATOMIC_ACQUIRE) == 0) return;
        while (__atomic_load_n(&g_sw_present_spin, __ATOMIC_RELAXED) != 0) {
            __asm__ __volatile__("yield" ::: "memory");
        }
    }
}
static int b04_sw_present_trylock(void)
{
    if (__atomic_exchange_n(&g_sw_present_spin, 1, __ATOMIC_ACQUIRE) == 0) return 1;
    ++g_sw_present_races;
    return 0;
}
static void b04_sw_present_unlock(void)
{
    __atomic_store_n(&g_sw_present_spin, 0, __ATOMIC_RELEASE);
}
unsigned b04_host_present_race_count(void);
unsigned b04_host_present_race_count(void)
{
    return g_sw_present_races;
}

void b04_host_present_stats(uint32_t *seq, uint32_t *presents,
                           uint32_t *drops, uint32_t *phase)
{
#ifdef B04_GPU
    if (sw_gpu) {
        B04Stats v=b04_gpu_stats();
        if (seq) *seq=v.published;
        if (presents) *presents=v.shown;
        if (drops) *drops=v.drops;
        if (phase) *phase=v.phase;
        return;
    }
#endif
    if (seq) *seq = g_sw_stage_published;
    if (presents) *presents = g_sw_stage_presents;
    if (drops) *drops = g_sw_stage_no_slot;
    if (phase) *phase = g_sw_disp_phase;
}

/* PLANB-56 M12: true frame-delivery accounting for the per-frame ring.
 * `drops` = producer could not find a FREE slot (the frame never became
 * READY); `overw` = a READY slot was superseded before the presenter claimed
 * it.  Together they are the two ways a guest frame fails to reach the panel,
 * and the baseline folded `overw` into `drops` on the P52PRES line. */
void b04_host_stage_delivery(uint32_t *drops, uint32_t *overw)
{
#ifdef B04_GPU
    if (sw_gpu) {
        B04Stats v=b04_gpu_stats();
        if (drops) *drops=v.drops;
        if (overw) *overw=v.skipped;
        return;
    }
#endif
    if (drops) *drops = g_sw_stage_no_slot;
    if (overw) *overw = g_sw_stage_overwritten;
}

/* Producer side: one CAS per candidate slot, no lock, no wait. */
static _Atomic int g_sw_pres_stop;
#include "t08_present.inc"
#ifdef B04_GPU
static uint32_t b04_sw_hash_canvas(const uint8_t *,uint32_t,uint32_t,uint32_t);
void b04_sw_gpu_waited(uint64_t since, bool timeout)
{
    atomic_fetch_add(&t14_pressure,1u);
    if (timeout) atomic_fetch_add(&t14_timeouts,1u);
    atomic_fetch_add(&t14_waiters,1u);
    t14_account_pressure(since);
}
/* Fresh game frames only. The return of dkQueuePresentImage is a
 * submission boundary, not device completion or external scanout. */
void b04_sw_gpu_result(uint32_t seq,uint32_t hash,uint64_t ready,
                       uint64_t acquired,uint64_t ended,bool submitted)
{
    b04_s11_stamp(seq,submitted?S11_SUBMIT:S11_SKIP,submitted?ended:armGetSystemTick());
    b04_t26_frame_submit(seq,hash,ready,acquired,ended,submitted?1:0);
    if (!submitted) {b04_ring_deliver(seq,0,0,0);return;}
    window_submit(seq,ready,ended);
    b04_t25_frame_submit(seq,ready,ended);
    if (t08_audit) t08_submit(seq,ended,hash,ready);
    b04_ring_deliver(seq,0,(uint32_t)((ended-acquired)*5u/96u),1);
}
#endif

void b04_host_present_frame(const uint8_t *bgra, uint32_t width, uint32_t height,
                            uint32_t pitch, uint32_t frame_index)
{
    b04_host_present_frame_va(0u, bgra, width, height, pitch, frame_index);
}

void b04_host_present_frame_va(uint32_t pix_va, const uint8_t *bgra, uint32_t width, uint32_t height,
                               uint32_t pitch, uint32_t frame_index)
{
    /* PLANB-M15-1: two clock reads only when the collector is enabled; the
     * publish/copy spans are accumulated into per-scene totals by the module
     * (no file I/O on this thread). */
    const uint64_t m15_t0 = m15_enabled() ? armGetSystemTick() : 0u;
    uint64_t m15_copy0 = 0u;
    (void)frame_index;
    b04_t25_frame_publish(frame_index);
    b04_t26_frame_publish(frame_index);
#ifdef B04_GPU
    if (sw_gpu) {
        unsigned t15m = atomic_load_explicit(&b04_t15_mode, memory_order_acquire);
        if (t15m == T15_VERIFY && pix_va && bgra && width == 1024u && height == 576u && pitch == 4096u) {
            b04_t15_verify_present(pix_va, bgra, frame_index);
        } else if (t15m == T15_RESIDENT && pix_va &&
                   atomic_load_explicit(&b04_t15_resident_va, memory_order_acquire) == pix_va) {
            if (b04_t15_present_frame(pix_va, bgra, width, height, pitch, frame_index, 0u)) {
                g_sw_fb_game_owns = 1;
                return;
            }
            /* If direct present could not run (e.g. non-canonical size), sync before CPU path. */
            if (atomic_load_explicit(&b04_t15_dirty_va, memory_order_acquire) == pix_va) {
                b04_t15_sync_to_cpu(pix_va, T15_SYNC_BITBLT);
            }
        }
        uint32_t hash=t08_audit && bgra && width<=1280u && height<=720u && pitch>=width*4u ?
                      b04_sw_hash_canvas(bgra,width,height,pitch) : 0u;
        if (b04_gpu_publish(bgra,width,height,pitch,false,frame_index,hash)) g_sw_fb_game_owns=1;
        return;
    }
    uint64_t copy_start=armGetSystemTick();
#endif
    /* PLANB-49 T6: from now on the game owns the NWindow and the boot
     * overlay stops painting for good.  Latched before any other work so a
     * concurrent overlay draw cannot interleave with this copy. */
    g_sw_fb_game_owns = 1;
    {
        static int owns_logged;
        if (!owns_logged) {
            owns_logged = 1;
            fprintf(stderr,
                    "SWITCH_OVERLAY handoff=game_owns frame=%u t_ms=%" PRIu64
                    " overlay_draws=%u\n",
                    frame_index, b04_sw_now_ms() - g_sw_boot_ms, g_sw_ovl_draws);
        }
    }
    if (!bgra || width == 0u || height == 0u) return;
    if (width > B04_SW_STAGE_MAX_W || height > B04_SW_STAGE_MAX_H) {
        ++g_sw_stage_bad;
        return;
    }
    uint64_t full_begin=0;
retry_slot:
    for (unsigned i = 0u; i < B04_SW_STAGE_SLOTS; ++i) {
        B04StageSlot *s = &g_sw_slots[i];
        uint32_t want = B04_SLOT_FREE;
        if (!__atomic_compare_exchange_n(&s->state, &want, B04_SLOT_WRITING,
                                         0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            continue;
        }
        if (full_begin) t14_account_pressure(full_begin);
        /* The slot is ours in WRITING: nobody else may read or write it, so
         * plain memcpy and plain metadata stores are enough. */
        if (m15_t0 != 0u) m15_copy0 = armGetSystemTick();
        if (pitch == width * 4u) {
            memcpy(s->px, bgra, (size_t)width * (size_t)height * 4u);
        } else {
            for (uint32_t y = 0u; y < height; ++y) {
                memcpy(s->px + (size_t)y * (size_t)width * 4u,
                       bgra + (size_t)y * (size_t)pitch, (size_t)width * 4u);
            }
        }
        s->w = width;
        s->h = height;
        s->pub_tick = armGetSystemTick();
        s->guest_seq = frame_index;
        /* Sequence first, then the release store of READY: a consumer that
         * acquires READY sees both the pixels and the seq. */
        __atomic_store_n(&s->seq,
                         __atomic_add_fetch(&g_sw_stage_pub_seq, 1u,
                                            __ATOMIC_RELAXED),
                         __ATOMIC_RELAXED);
        __atomic_store_n(&s->state, B04_SLOT_READY, __ATOMIC_RELEASE);
        ++g_sw_stage_published;
        t08_notify();
#ifdef B04_GPU
        sw_cpu_copy_ticks=armGetSystemTick()-copy_start;
#endif
        if (m15_t0 != 0u) {
            uint64_t now = armGetSystemTick();
            m15_phase_accum(M15_PH_PUBLISH, now - m15_t0, 1u);
            if (m15_copy0 != 0u) {
                m15_phase_accum(M15_PH_PUBLISH_COPY, now - m15_copy0, 1u);
            }
        }
        return;
    }
    if (t14_fifo && !g_sw_pres_stop) {
        if (!full_begin) {
            full_begin=armGetSystemTick();
            atomic_fetch_add(&t14_pressure,1u);
            atomic_fetch_add(&t14_waiters,1u);
            goto retry_slot; /* recheck after enrollment, no missed release */
        }
        if (armGetSystemTick()-full_begin<960000u) {
            (void)waitSingle(waiterForUEvent(&t14_free),1000000ll);
            goto retry_slot;
        }
        atomic_fetch_add(&t14_timeouts,1u);
    }
    if (full_begin) t14_account_pressure(full_begin);
    /* Default policy is still nonblocking. FIFO reports deadline misses
     * as real drops instead of claiming a successful submission. */
    ++g_sw_stage_no_slot;
}

/* Consumer side: claim the newest READY slot and recycle the ones it made
 * obsolete.  Returns the slot index + 1, or 0 when nothing is READY. */
static unsigned b04_sw_stage_claim(uint32_t *w, uint32_t *h, const uint8_t **px,
                                   uint32_t *seq, uint64_t *pub_tick,
                                   uint32_t *guest_seq)
{
    for (unsigned attempt = 0u; attempt < 4u; ++attempt) {
        unsigned best_i = 0u, have = 0u;
        uint32_t best_seq = 0u;
        for (unsigned i = 0u; i < B04_SW_STAGE_SLOTS; ++i) {
            B04StageSlot *s = &g_sw_slots[i];
            uint32_t st;
            if (__atomic_load_n(&s->state, __ATOMIC_ACQUIRE) != B04_SLOT_READY) continue;
            st = __atomic_load_n(&s->seq, __ATOMIC_RELAXED);
            if (!have || (t14_fifo ? (int32_t)(st-best_seq)<0 : st>best_seq)) {
                best_seq=st; best_i=i; have=1u;
            }
        }
        if (!have) return 0u;
        /* Recycle older READY slots first: they will never be shown any more,
         * and freeing them before claiming the winner is what gives the
         * producer a FREE slot back as early as possible. */
        for (unsigned i = 0u; !t14_fifo && i < B04_SW_STAGE_SLOTS; ++i) {
            B04StageSlot *s = &g_sw_slots[i];
            uint32_t want = B04_SLOT_READY;
            if (i == best_i) continue;
            if (__atomic_load_n(&s->state, __ATOMIC_ACQUIRE) != B04_SLOT_READY) continue;
            if (__atomic_load_n(&s->seq, __ATOMIC_RELAXED) >= best_seq) continue;
            if (__atomic_compare_exchange_n(&s->state, &want, B04_SLOT_FREE,
                                            0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                ++g_sw_stage_overwritten;
            }
        }
        {
            B04StageSlot *s = &g_sw_slots[best_i];
            uint32_t want = B04_SLOT_READY;
            if (__atomic_compare_exchange_n(&s->state, &want, B04_SLOT_READING,
                                            0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                *w = s->w;
                *h = s->h;
                *px = s->px;
                *seq = best_seq;
                if (pub_tick != NULL) *pub_tick = s->pub_tick;
                if (guest_seq != NULL) *guest_seq = s->guest_seq;
                return best_i + 1u;
            }
        }
        /* Lost the CAS to a producer that cannot happen (only the consumer
         * leaves READY) or to a superseded recycle above; rescan. */
    }
    return 0u;
}

static void b04_sw_stage_release(unsigned claimed)
{
    if (claimed == 0u || claimed > B04_SW_STAGE_SLOTS) return;
    __atomic_store_n(&g_sw_slots[claimed - 1u].state, B04_SLOT_FREE,
                     __ATOMIC_RELEASE);
    if (t14_fifo && atomic_load(&t14_waiters)) ueventSignal(&t14_free);
}

/* ------------------------------------------------------------------ */
/* PLANB-55 M4: dynamic destination geometry + the 576p direct row.   */
/*                                                                    */
/* Two output shapes share one presenter:                                */
/*                                                                    */
/*   * 1024x576 swapchain (g_sw_fb_direct, the new default): the           */
/*     guest frame already has the panel's pixel count, so a present is    */
/*     a straight BGRA -> RGBA8888 row copy with alpha forced to 0xFF and  */
/*     no scaling at all.  Horizon OS stretches 576p to 720p/1080p.      */
/*   * 1280x720 swapchain (legacy / b04-fb720.txt / create fallback): the  */
/*     old 4:5 NEON kernel stays the fast path when the frame is 1024     */
/*     wide, and the LUT path handles every other shape.                 */
/*                                                                    */
/* The index maps are built against the *actual* destination width/height  */
/* (`(dx * w) / dst_w`), not the hardcoded 1280x720 of the old build, so a  */
/* 576p destination in LUT mode is correct too.  Both maps live in fixed    */
/* 1280/720 arrays because that is the largest swapchain the harness can    */
/* ask for; the loops use g_sw_map_dw/dh.                                  */
/* ------------------------------------------------------------------ */
#define B04_SW_SCALE_W 1280u
#define B04_SW_SCALE_H 720u
static uint16_t g_sw_sx[B04_SW_SCALE_W];
static uint16_t g_sw_sy[B04_SW_SCALE_H];
static uint32_t g_sw_map_w, g_sw_map_h;        /* source (guest frame) */
static uint32_t g_sw_map_dw = B04_SW_SCALE_W;  /* destination */
static uint32_t g_sw_map_dh = B04_SW_SCALE_H;

/* Output byte p (of 16) is byte {2,1,0,x}[p & 3] of source pixel
 * {0,0,1,2,3}[p >> 2]: byte 2 becomes byte 0 (the guest R low byte), byte 1
 * stays, byte 0 becomes byte 2; the alpha byte is replaced by the OR. */
static const uint8_t b04_sw_tbl45[16] __attribute__((aligned(16))) = {
    2u, 1u, 0u, 3u,   2u, 1u, 0u, 3u,   6u, 5u, 4u, 7u,  10u, 9u, 8u, 11u
};

/* Straight BGRA -> RGBA8888: four sources -> four destinations, no scaling. */
static const uint8_t b04_sw_tbl_copy[16] __attribute__((aligned(16))) = {
    2u, 1u, 0u, 3u,   6u, 5u, 4u, 7u,  10u, 9u, 8u, 11u,  14u, 13u, 12u, 15u
};

static void b04_sw_build_map(uint32_t w, uint32_t h, uint32_t dw, uint32_t dh)
{
    uint32_t dx, dy;
    if (dw > B04_SW_SCALE_W) dw = B04_SW_SCALE_W;
    if (dh > B04_SW_SCALE_H) dh = B04_SW_SCALE_H;
    for (dx = 0u; dx < dw; ++dx) {
        g_sw_sx[dx] = (uint16_t)((dx * w) / dw);
    }
    for (dy = 0u; dy < dh; ++dy) {
        g_sw_sy[dy] = (uint16_t)((dy * h) / dh);
    }
    g_sw_map_w = w;
    g_sw_map_h = h;
    g_sw_map_dw = dw;
    g_sw_map_dh = dh;
}

/* One destination row of the exact 1024 -> 1280 4:5 map. */
static void b04_sw_scale_row_45(uint32_t *drow, const uint8_t *srow)
{
    uint8x16_t tbl = vld1q_u8(b04_sw_tbl45);
    uint8x16_t amask = vreinterpretq_u8_u32(vdupq_n_u32(0xFF000000u));
    uint32_t g;
    for (g = 0u; g < (B04_SW_SCALE_W / 5u); ++g) {
        const uint8_t *q = srow + (size_t)g * 16u;
        uint8x16_t sv = vld1q_u8(q);
        uint8x16_t rv = vorrq_u8(vqtbl1q_u8(sv, tbl), amask);
        vst1q_u8((uint8_t *)(void *)(drow + g * 5u), rv);
        /* The fifth pixel is source pixel 3: the same expression the scalar
         * loop used, so the channel swap and the forced alpha match. */
        drow[g * 5u + 4u] = (uint32_t)q[14] | ((uint32_t)q[13] << 8) |
                            ((uint32_t)q[12] << 16) | 0xFF000000u;
    }
}

/* One destination row of the 1:1 BGRA -> RGBA8888 copy (576p direct mode).
 * Same channel swap and forced alpha as every other path, four pixels per
 * 16-byte load, no map table. */
static void b04_sw_copy_row_576(uint32_t *drow, const uint8_t *srow, uint32_t n)
{
    uint8x16_t tbl = vld1q_u8(b04_sw_tbl_copy);
    uint8x16_t amask = vreinterpretq_u8_u32(vdupq_n_u32(0xFF000000u));
    uint32_t i = 0u;
    for (; i + 4u <= n; i += 4u) {
        uint8x16_t sv = vld1q_u8(srow + (size_t)i * 4u);
        vst1q_u8((uint8_t *)(void *)(drow + i),
                 vorrq_u8(vqtbl1q_u8(sv, tbl), amask));
    }
    for (; i < n; ++i) {
        const uint8_t *p = srow + (size_t)i * 4u;
        drow[i] = (uint32_t)p[2] | ((uint32_t)p[1] << 8) |
                  ((uint32_t)p[0] << 16) | 0xFF000000u;
    }
}

static void b04_sw_scale_row_lut(uint32_t *drow, const uint8_t *srow)
{
    uint32_t dx;
    for (dx = 0u; dx < g_sw_map_dw; ++dx) {
        const uint8_t *p = srow + (size_t)g_sw_sx[dx] * 4u;
        drow[dx] = (uint32_t)p[2] | ((uint32_t)p[1] << 8) |
                   ((uint32_t)p[0] << 16) | 0xFF000000u;
    }
}

/* One-shot proof, run from the presenter thread before the first present:
 * (a) the 4:5 pattern IS the old division, for every dx and dy the 720p
 * panel will ever ask for; (b) the NEON row kernel reproduces the scalar
 * formula byte for byte on a synthetic 1024-wide row; (c) the 576p direct
 * row kernel reproduces the same scalar formula for every pixel of a
 * 1024-wide row (the no-scale path). */
static int b04_sw_scale_selftest(void)
{
    static const uint8_t pat[5] = {0u, 0u, 1u, 2u, 3u};
    static uint8_t src[B04_SW_SCALE_W * 4u] __attribute__((aligned(16)));
    static uint32_t out[B04_SW_SCALE_W] __attribute__((aligned(16)));
    uint32_t dx, dy;
    int ok = 1, copy_ok = 1;
    for (dx = 0u; dx < B04_SW_SCALE_W; ++dx) {
        if (4u * (dx / 5u) + pat[dx % 5u] != (dx * 1024u) / B04_SW_SCALE_W) ok = 0;
    }
    for (dy = 0u; dy < B04_SW_SCALE_H; ++dy) {
        if (4u * (dy / 5u) + pat[dy % 5u] != (dy * 576u) / B04_SW_SCALE_H) ok = 0;
    }
    for (dx = 0u; dx < (B04_SW_SCALE_W * 4u); ++dx) {
        src[dx] = (uint8_t)((dx * 37u + 11u) & 0xFFu);
    }
    b04_sw_scale_row_45(out, src);
    for (dx = 0u; dx < B04_SW_SCALE_W; ++dx) {
        uint32_t sx = (dx * 1024u) / B04_SW_SCALE_W;
        const uint8_t *p = src + (size_t)sx * 4u;
        uint32_t want = (uint32_t)p[2] | ((uint32_t)p[1] << 8) |
                        ((uint32_t)p[0] << 16) | 0xFF000000u;
        if (out[dx] != want) { ok = 0; break; }
    }
    /* (c) 576p direct: identity map, 1024 pixels, alpha forced. */
    for (dx = 0u; dx < B04_SW_FB_NATIVE_W; ++dx) out[dx] = 0u;
    b04_sw_copy_row_576(out, src, B04_SW_FB_NATIVE_W);
    for (dx = 0u; dx < B04_SW_FB_NATIVE_W; ++dx) {
        const uint8_t *p = src + (size_t)dx * 4u;
        uint32_t want = (uint32_t)p[2] | ((uint32_t)p[1] << 8) |
                        ((uint32_t)p[0] << 16) | 0xFF000000u;
        if (out[dx] != want) { copy_ok = 0; break; }
    }
    {
        char line[224];
        snprintf(line, sizeof(line),
                 "SCALE_SELFTEST 4to5=%d row=%d copy576=%d dx=%u dy=%u ok=%d",
                 ok, ok, copy_ok, B04_SW_SCALE_W, B04_SW_SCALE_H, ok && copy_ok);
        b04_sw_evidence(line);
        fprintf(stderr, "%s\n", line);
    }
    return ok && copy_ok;
}

/* Presenter timing, host thread only: ms per present split into the scale
 * loop and framebufferBegin/End, reported every 30 presents. */
static uint64_t g_sw_scale_ticks, g_sw_fb_ticks;
static uint32_t g_sw_scale_n;
static uint64_t b04_sw_tick_hz;
/* PLANB-52 in-run A/B: with sdmc:/muramasa/b04-scale-ab.txt present the
 * presenter alternates the 4:5 NEON row kernel and the scalar LUT row loop on
 * successive presents and reports both averages in the same run, so the
 * comparison is immune to the machine drifting between runs.  Without the
 * file every present uses the NEON kernel. */
static int g_sw_scale_ab;
static uint32_t g_sw_scale_ab_flip;
static uint64_t g_sw_scale_neon_ticks, g_sw_scale_lut_ticks;
static uint32_t g_sw_scale_neon_n, g_sw_scale_lut_n;

static double b04_sw_ticks_to_ms(uint64_t t)
{
    if (b04_sw_tick_hz == 0u) return 0.0;
    return (double)t * 1000.0 / (double)b04_sw_tick_hz;
}

static uint64_t b04_sw_ticks_to_us(uint64_t t)
{
    if (b04_sw_tick_hz == 0u) return 0u;
    return (t * 1000000ull) / b04_sw_tick_hz;
}

/* PLANB-55 M1: a crisp 16x16 arrow drawn by the presenter after the scale and
 * before framebufferEnd.  0 = transparent, 1 = black outline, 2 = white fill.
 * It is only painted while the player has moved the stick/D-pad or touched the
 * panel within the last 4 seconds, so it never covers a VN text box.
 *
 * PLANB-55 M9: the mask moved to file scope so the deko3d backend can build the
 * same arrow as a 16x16 storage buffer and draw it with cursor.frag. */
static const uint8_t arrow[16][16] = {
        {1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
        {1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
        {1,2,1,0,0,0,0,0,0,0,0,0,0,0,0,0},
        {1,2,2,1,0,0,0,0,0,0,0,0,0,0,0,0},
        {1,2,2,2,1,0,0,0,0,0,0,0,0,0,0,0},
        {1,2,2,2,2,1,0,0,0,0,0,0,0,0,0,0},
        {1,2,2,2,2,2,1,0,0,0,0,0,0,0,0,0},
        {1,2,2,2,2,2,2,1,0,0,0,0,0,0,0,0},
        {1,2,2,2,2,2,2,2,1,0,0,0,0,0,0,0},
        {1,2,2,2,2,1,1,1,1,1,0,0,0,0,0,0},
        {1,2,2,1,2,2,1,0,0,0,0,0,0,0,0,0},
        {1,2,1,0,1,2,2,1,0,0,0,0,0,0,0,0},
        {1,1,0,0,1,2,2,1,0,0,0,0,0,0,0,0},
        {1,0,0,0,0,1,2,2,1,0,0,0,0,0,0,0},
        {0,0,0,0,0,1,2,2,1,0,0,0,0,0,0,0},
        {0,0,0,0,0,0,1,1,1,0,0,0,0,0,0,0},
};
static void b04_sw_draw_cursor(uint32_t *dst, uint32_t stride_px,
                              uint32_t dst_w, uint32_t dst_h)
{
    int32_t px = (int32_t)(((int64_t)g_sw_cursor_x * (int64_t)dst_w) /
                           B04_SW_GUEST_W);
    int32_t py = (int32_t)(((int64_t)g_sw_cursor_y * (int64_t)dst_h) /
                           B04_SW_GUEST_H);
    const uint32_t black = 0xFF000000u;
    const uint32_t white = 0xFFFFFFFFu;
    for (int32_t y = 0; y < 16; ++y) {
        int32_t dy = py + y;
        if (dy < 0 || dy >= (int32_t)dst_h) continue;
        uint32_t *row = dst + (size_t)dy * stride_px;
        for (int32_t x = 0; x < 16; ++x) {
            int32_t dx = px + x;
            uint8_t v = arrow[y][x];
            if (v == 0u || dx < 0 || dx >= (int32_t)dst_w) continue;
            row[dx] = (v == 1u) ? black : white;
        }
    }
}

/* Host presenter: one thread owns framebufferBegin/End from here on. */
static Thread g_sw_pres_thread;

static bool sw_pres_started;

/* PLANB-56 M12: content-change accounting.  The baseline P52PRES line printed
 * `uniq=` from the same counter as `presents=`, so a re-presented identical
 * canvas counted as a new frame and "effective FPS" could not be measured at
 * all.  These three counters split a 30-present window into
 *
 *   changed   the guest canvas really differs from the previous present
 *   same      byte-identical content fingerprint: not a new frame
 *   submitted framebufferEnd() returned for it (the display accepted it)
 *
 * The fingerprint is a 64x32 point sample of the guest canvas (the same grid
 * the ring uses), ~30 us, and it runs on src before the cursor overlay is
 * drawn, so it describes the guest's frame and not our decoration. */
static uint32_t g_sw_last_content;
static int g_sw_content_valid;
static uint32_t g_sw_p30_changed, g_sw_p30_same, g_sw_p30_submitted;

static uint32_t b04_sw_hash_canvas(const uint8_t *bgra, uint32_t w,
                                   uint32_t h, uint32_t pitch)
{
    uint32_t hash = 2166136261u;
    uint32_t gy, gx;
    if (bgra == NULL || w < 64u || h < 32u) return 0u;
    for (gy = 0u; gy < 32u; ++gy) {
        const uint8_t *row = bgra + (size_t)((gy * h) / 32u) * (size_t)pitch;
        for (gx = 0u; gx < 64u; ++gx) {
            const uint8_t *p = row + (size_t)((gx * w) / 64u) * 4u;
            uint32_t v = ((uint32_t)(p[0] >> 2) << 16) |
                         ((uint32_t)(p[1] >> 2) << 8) |
                         (uint32_t)(p[2] >> 2);
            hash = (hash ^ v) * 16777619u;
            hash ^= hash >> 15;
        }
    }
    return hash != 0u ? hash : 1u;
}
static u8 g_sw_pres_stack[0x10000] __attribute__((aligned(0x1000)));
#ifdef B04_GPU
/* One 64-bit publication prevents cross-sample cursor x/y and timestamp reads. */
static void sw_publish_cursor(void) {
    sw_cursor_snapshot = (g_sw_cursor_moved_ms<<32) |
                         ((uint64_t)(uint32_t)g_sw_cursor_y<<16) | (uint32_t)g_sw_cursor_x;
}
#endif

static void b04_sw_present_thread_fn(void *arg)
{
    uint32_t shown = 0u;
    uint32_t core = 0u;
    (void)arg;
    b04_p2_host_thread();
    /* PLANB-55 M4: the thread is *created* with cpuid 1, but only the kernel
     * knows where it really runs, so the actual processor number is logged
     * once here and in every P52PRES line. */
    core = (uint32_t)svcGetCurrentProcessorNumber();
    g_sw_core_present = core;
    fprintf(stderr,
            "SWITCH_AFFINITY thread=presenter want_core=1 prio=0x20"
            " actual_core=%u\n", core);
    fflush(stderr);
#ifdef B04_GPU
    /* PLANB-55 M9: with a deko3d backend the swapchain belongs to gpu.c, so
     * this thread only pumps present/readback.  The three-slot lock-free
     * staging ring above stays untouched and is still what a `cpu` run uses. */
    if (sw_gpu) {
        while (!g_sw_pres_stop) {
            uint64_t snap=sw_cursor_snapshot;
            uint32_t moved=(uint32_t)(snap>>32);
            B04Cursor c={snap&65535u,(snap>>16)&65535u,
                         moved && (uint32_t)b04_sw_now_ms()-moved<B04_SW_CURSOR_IDLE_MS};
            uint64_t t_pump = m15_enabled() ? armGetSystemTick() : 0u;
            int pumped = b04_gpu_pump(c) ? 1 : 0;
            if (t_pump != 0u) {
                m15_phase_accum(M15_PH_GPU_PUMP,
                                armGetSystemTick() - t_pump, 1u);
            }
            if (!pumped) svcSleepThread(1000000ull);
        }
        return;
    }
#endif
    {
    uint64_t m15_prev_end = armGetSystemTick();
    uint64_t m15_claim_tick = 0u;
    uint64_t m15_present_end = 0u;
    uint32_t m15_content = 0u;
    while (!g_sw_pres_stop) {
        uint32_t w = 0u, h = 0u, seq = 0u;
        uint32_t gseq = 0u;
        uint64_t pub_tick = 0u;
        const uint8_t *src = NULL;
        unsigned seen = t08_event_present ? __atomic_load_n(&t08_generation,__ATOMIC_ACQUIRE) : 0u;
        unsigned claimed = b04_sw_stage_claim(&w, &h, &src, &seq, &pub_tick,
                                              &gseq);
        if (claimed == 0u || src == NULL) {
            uint64_t t0 = m15_enabled() ? armGetSystemTick() : 0u;
            t08_wait(seen);
            if (t0 != 0u) {
                m15_phase_accum(M15_PH_PRESENTER_NOSLOT,
                                armGetSystemTick() - t0, 1u);
            }
            continue;
        }
        /* PLANB-M15-1: claim time, publisher timestamp and a real content
         * fingerprint, so "submit rate" and "effective new frame rate" can be
         * separated afterwards.  The fingerprint reads the slot the presenter
         * already owns and is charged to its own phase. */
        {
            uint64_t t_claim = armGetSystemTick();
            if (m15_enabled()) {
                m15_phase_accum(M15_PH_PRESENTER_IDLE,
                                t_claim - m15_prev_end, 1u);
            }
            m15_claim_tick = t_claim;
        }
        b04_sw_fb_ensure();
        if (!g_sw_fb_ready) {
            b04_sw_stage_release(claimed);
            svcSleepThread(16000000ull);
            continue;
        }
        {
            uint64_t t_fp = m15_enabled() ? armGetSystemTick() : 0u;
            m15_content = t_fp ? m15_fingerprint(src, w, h, w * 4u) : 0u;
            if (t_fp != 0u) {
                m15_phase_accum(M15_PH_FINGERPRINT,
                                armGetSystemTick() - t_fp, 1u);
            }
        }
        /* PLANB-56 M12: does this present show new content at all? */
        {
            uint32_t fresh = b04_sw_hash_canvas(src, w, h, w * 4u);
            if (fresh != 0u) {
                if (g_sw_content_valid && fresh == g_sw_last_content) {
                    ++g_sw_p30_same;
                } else {
                    ++g_sw_p30_changed;
                }
                g_sw_last_content = fresh;
                g_sw_content_valid = 1;
            }
        }
        g_sw_disp_phase = 1u;
        b04_sw_present_lock();
        g_sw_disp_phase = 2u;
        uint32_t stride = 0u;
        uint64_t t_fb0 = armGetSystemTick();
        uint32_t *dst = (uint32_t *)framebufferBegin(&g_sw_fb, &stride);
        b04_p2_add(B04_P2_PRESENT_BEGIN,
                   b04_sw_ticks_to_us(armGetSystemTick() - t_fb0), 1u);
        if (m15_enabled()) {
            m15_phase_accum(M15_PH_FB_BEGIN,
                            armGetSystemTick() - t_fb0, 1u);
        }
        if (dst != NULL) {
            uint32_t dst_stride_px = stride / 4u;
            uint32_t dst_w = (uint32_t)g_sw_fb_w, dst_h = (uint32_t)g_sw_fb_h;
            uint64_t t_scale0 = armGetSystemTick();
#ifdef B04_GPU
            /* PLANB-55 M9: the CPU baseline sample counts the producer's copy
             * plus this presenter's scale work, exactly the interval the M9
             * documentation defines for the cpu mode. */
            uint64_t work_start = t_scale0, copy_ticks = sw_cpu_copy_ticks;
            uint64_t cpu_ticks = 0u;
#endif
            int direct = (g_sw_fb_direct && w == dst_w && h == dst_h);
            int use45 = (!direct && w == 1024u && dst_w == B04_SW_SCALE_W);
            g_sw_disp_phase = 3u;
            if (g_sw_fb_stride_px == 0u) {
                g_sw_fb_stride_px = dst_stride_px;
                fprintf(stderr,
                        "SWITCH_FB_MODE swapchain=%dx%d stride_px=%u bytes=%u\n",
                        g_sw_fb_w, g_sw_fb_h, dst_stride_px, stride);
                fflush(stderr);
            }
            if (use45 && g_sw_scale_ab != 0 && (g_sw_scale_ab_flip & 1u) != 0u) {
                use45 = 0;    /* A/B: this present takes the scalar path */
            }
            ++g_sw_scale_ab_flip;
            if (direct) {
                /* 576p direct: the swapchain already has the guest's pixel
                 * count, so this is a row copy and Horizon OS scales. */
                uint32_t rows = h < dst_h ? h : dst_h;
                uint32_t cols = w < dst_w ? w : dst_w;
                for (uint32_t dy = 0u; dy < rows; ++dy) {
                    b04_sw_copy_row_576(dst + (size_t)dy * (size_t)dst_stride_px,
                                        src + (size_t)dy * (size_t)w * 4u, cols);
                }
            } else {
                if (w != g_sw_map_w || h != g_sw_map_h ||
                    dst_w != g_sw_map_dw || dst_h != g_sw_map_dh) {
                    b04_sw_build_map(w, h, dst_w, dst_h);
                }
                for (uint32_t dy = 0u; dy < g_sw_map_dh; ++dy) {
                    uint32_t sy = g_sw_sy[dy];
                    const uint8_t *srow = src + (size_t)sy * (size_t)w * 4u;
                    uint32_t *drow = dst + (size_t)dy * (size_t)dst_stride_px;
                    if (use45) {
                        /* The exact 4:5 map: 4 source pixels -> 5 dest pixels,
                         * channel-swapped and alpha-forced, no division. */
                        b04_sw_scale_row_45(drow, srow);
                    } else {
                        b04_sw_scale_row_lut(drow, srow);
                    }
                }
            }
            {
                uint64_t dt = armGetSystemTick() - t_scale0;
                g_sw_scale_ticks += dt;
                b04_p2_add(B04_P2_PRESENT_SCALE, b04_sw_ticks_to_us(dt), 1u);
                if (m15_enabled()) m15_phase_accum(M15_PH_SCALE, dt, 1u);
                if (use45) {
                    g_sw_scale_neon_ticks += dt;
                    ++g_sw_scale_neon_n;
                } else {
                    g_sw_scale_lut_ticks += dt;
                    ++g_sw_scale_lut_n;
                }
            }
            if (g_sw_cursor_moved_ms != 0u &&
                (b04_sw_now_ms() - g_sw_cursor_moved_ms) < B04_SW_CURSOR_IDLE_MS) {
                uint64_t t_cur = m15_enabled() ? armGetSystemTick() : 0u;
                b04_sw_draw_cursor(dst, dst_stride_px, dst_w, dst_h);
                if (t_cur != 0u) {
                    m15_phase_accum(M15_PH_CURSOR,
                                    armGetSystemTick() - t_cur, 1u);
                }
            }
            shown = seq;
            ++g_sw_stage_presents;
            /* The pixels were consumed: hand the slot straight back while the
             * display end-wait below is still outstanding. */
            b04_sw_stage_release(claimed);
            claimed = 0u;
            g_sw_disp_phase = 4u;
            {
                uint64_t t_end = armGetSystemTick();
#ifdef B04_GPU
                cpu_ticks = t_end - work_start;
#endif
                framebufferEnd(&g_sw_fb);
                uint64_t end_tick = armGetSystemTick();
                b04_p2_add(B04_P2_PRESENT_END,
                           b04_sw_ticks_to_us(end_tick - t_end), 1u);
                m15_present_end = end_tick;
                if (m15_enabled()) {
                    m15_phase_accum(M15_PH_FB_END, end_tick - t_end, 1u);
                    m15_phase_accum(M15_PH_PRESENT_TOTAL,
                                    end_tick - m15_claim_tick, 1u);
                }
            }
            g_sw_fb_ticks += armGetSystemTick() - t_fb0;
            /* PLANB-56 M12: framebufferEnd() returned, so this frame really
             * completed.  `host_wait_us` is claim -> framebufferBegin (the
             * display lock) and `host_present_us` is Begin -> End (the blit
             * plus the display wait), the two halves the presenter owns. */
            {
                uint64_t now_t = armGetSystemTick();
                ++g_sw_p30_submitted;
                if (t08_audit) t08_submit(gseq,m15_present_end,g_sw_last_content,pub_tick);
                b04_ring_deliver(gseq,
                                 (uint32_t)b04_sw_ticks_to_us(t_fb0 -
                                                              m15_claim_tick),
                                 (uint32_t)b04_sw_ticks_to_us(now_t - t_fb0),
                                 1);
            }
#ifdef B04_GPU
            b04_m9_sample("cpu", copy_ticks + cpu_ticks, armGetSystemTick());
#endif
            ++g_sw_scale_n;
            if ((g_sw_scale_n % 30u) == 0u) {
                char line[512];
                snprintf(line, sizeof(line),
                         "P52PRES presents=%u t_ms=%llu scale_ms=%.3f"
                         " scale_neon_ms=%.3f scale_lut_ms=%.3f fb_ms=%.3f"
                         " n=%u/%u/%u seq=%u shown=%u drops=%u races=%u"
                         " w=%u h=%u dst=%ux%u direct=%d ab=%d"
                         " pub=%u uniq=%u chg=%u same=%u subm=%u"
                         " overw=%u bad=%u core=%u",
                         (unsigned)g_sw_stage_presents,
                         (unsigned long long)(b04_sw_now_ms() - g_sw_boot_ms),
                         b04_sw_ticks_to_ms(g_sw_scale_ticks) /
                             (double)(g_sw_scale_n != 0u ? g_sw_scale_n : 1u),
                         b04_sw_ticks_to_ms(g_sw_scale_neon_ticks) /
                             (double)(g_sw_scale_neon_n != 0u ? g_sw_scale_neon_n : 1u),
                         b04_sw_ticks_to_ms(g_sw_scale_lut_ticks) /
                             (double)(g_sw_scale_lut_n != 0u ? g_sw_scale_lut_n : 1u),
                         b04_sw_ticks_to_ms(g_sw_fb_ticks),
                         g_sw_scale_n, g_sw_scale_neon_n, g_sw_scale_lut_n,
                         (unsigned)g_sw_stage_published,
                         (unsigned)shown, (unsigned)g_sw_stage_no_slot,
                         g_sw_present_races,
                         (unsigned)g_sw_map_w, (unsigned)g_sw_map_h,
                         g_sw_fb_w, g_sw_fb_h, g_sw_fb_direct, g_sw_scale_ab,
                         (unsigned)g_sw_stage_published,
                         (unsigned)g_sw_stage_presents,
                         (unsigned)g_sw_p30_changed,
                         (unsigned)g_sw_p30_same,
                         (unsigned)g_sw_p30_submitted,
                         (unsigned)g_sw_stage_overwritten,
                         (unsigned)g_sw_stage_bad,
                         (unsigned)svcGetCurrentProcessorNumber());
                if (t08_event_present) t08_enqueue(line);
                else {
                    b04_sw_evidence(line);
                    fprintf(stderr, "%s\n", line);
                    fflush(stderr);
                }
                g_sw_p30_changed = 0u;
                g_sw_p30_same = 0u;
                g_sw_p30_submitted = 0u;
                g_sw_scale_ticks = 0u;
                g_sw_fb_ticks = 0u;
                g_sw_scale_n = 0u;
                g_sw_scale_neon_ticks = 0u;
                g_sw_scale_lut_ticks = 0u;
                g_sw_scale_neon_n = 0u;
                g_sw_scale_lut_n = 0u;
            }
        }
        b04_sw_present_unlock();
        g_sw_disp_phase = 0u;
        if (claimed != 0u) b04_sw_stage_release(claimed);
        if (m15_present_end != 0u) {
            if (m15_enabled()) {
                m15_frame(seq, pub_tick, m15_claim_tick, m15_present_end,
                          m15_content, 0, (uint32_t)g_sw_stage_no_slot,
                          (uint32_t)g_sw_stage_overwritten, 0u);
            }
            m15_prev_end = m15_present_end;
            m15_present_end = 0u;
        }
        if (!t08_event_present) svcSleepThread(1000000ull);
    }
    }
}

static void b04_sw_present_start(void)
{
    Result rc;
    t08_present_init();
    b04_sw_tick_hz = (uint64_t)armGetSystemTickFreq();
    b04_sw_build_map(1024u, 576u, B04_SW_SCALE_W, B04_SW_SCALE_H);
    {
        FILE *ab = fopen("sdmc:/muramasa/b04-scale-ab.txt", "rb");
        if (ab != NULL) { fclose(ab); g_sw_scale_ab = 1; }
    }
    (void)b04_sw_scale_selftest();
    /* PLANB-55 M4: presenter pinned to core 1 at 0x20 (higher than the guest
     * threads' 0x3B on core 0).  If the kernel refuses core 1, fall back to
     * "any core" (-2) instead of failing to start the display; the actual
     * processor is logged by the thread either way. */
    rc = threadCreate(&g_sw_pres_thread, b04_sw_present_thread_fn, NULL,
                      g_sw_pres_stack, sizeof(g_sw_pres_stack), 0x20, 1);
    if (R_FAILED(rc)) {
        fprintf(stderr,
                "PRESENT_AFFINITY want_core=1 create_rc=0x%08x fallback_cpuid=-2\n",
                (unsigned)rc);
        rc = threadCreate(&g_sw_pres_thread, b04_sw_present_thread_fn, NULL,
                          g_sw_pres_stack, sizeof(g_sw_pres_stack), 0x20, -2);
    }
    if (R_FAILED(rc)) {
        fprintf(stderr, "PRESENT threadCreate failed rc=0x%08x\n", (unsigned)rc);
        return;
    }
    rc = threadStart(&g_sw_pres_thread);
    if (R_FAILED(rc)) {
        fprintf(stderr, "PRESENT threadStart failed rc=0x%08x\n", (unsigned)rc);
        threadClose(&g_sw_pres_thread);
        return;
    }
    /* PLANB-M15-1: register the live handle for ThreadTickCount. */
    g_m15_pres_slot = m15_register_thread(M15_ROLE_PRESENTER, 0,
                                          &g_sw_pres_thread);
    if (g_m15_pres_slot != 0) {
    }
    sw_pres_started = true;
}

static void b04_sw_present_stop(void)
{
    if (!sw_pres_started) return;
    g_sw_pres_stop = 1;
    if (t14_fifo && !t14_gpu_output) ueventSignal(&t14_free);
    t08_notify();
    if (g_m15_pres_slot != 0) {
        m15_unregister_thread(g_m15_pres_slot);
        g_m15_pres_slot = 0;
    }
    threadWaitForExit(&g_sw_pres_thread);
    threadClose(&g_sw_pres_thread);
}

/* --- Switch ARM64 real audio output: libnx audout fed by the guest mixer --- */
/* PLANB-55 M1: libnx documents AudioOutBuffer.buffer as "aligned to 0x1000
 * bytes" and buffer_size likewise.  A 1024-frame stereo s16 block is exactly
 * 4096 bytes = 0x1000, and the array is 0x1000-aligned, so every appended
 * buffer satisfies both constraints.  The static assertion makes a future
 * frame-count change fail the build instead of producing an unaligned
 * submission that only real hardware rejects. */
#define B04_SW_AUDIO_FRAMES 1024u
#define B04_SW_AUDIO_BUFFERS 6u
#define B04_SW_AUDIO_RATE 48000u
#define B04_SW_AUDIO_BYTES (B04_SW_AUDIO_FRAMES * 4u)
_Static_assert((B04_SW_AUDIO_BYTES & 0xFFFu) == 0u,
               "audout buffer size must be a multiple of 0x1000");

static Thread g_sw_audio_thread;
static volatile int g_sw_audio_stop = 1;
static volatile int g_sw_audio_ready = 0;
static u8 g_sw_audio_stack[0x10000] __attribute__((aligned(0x1000)));

/* Compact audout telemetry, read by the monitor thread for AUDIO_OUT_STATS. */
static volatile uint32_t g_audio_submit_rc = 0xFFFFFFFFu;
static volatile uint32_t g_audio_last_rc = 0xFFFFFFFFu;
static volatile uint32_t g_audio_refills;
static volatile uint32_t g_audio_refill_bad;
static volatile uint32_t g_audio_underruns;
static volatile uint32_t g_audio_inflight;
static volatile uint32_t g_audio_inflight_min = B04_SW_AUDIO_BUFFERS;
static volatile uint64_t g_audio_mix_us_total, g_audio_mix_us_max;
static volatile uint32_t g_audio_mix_blocks;
static volatile uint32_t g_audio_align_ok;

static void b04_sw_audio_stats_line(char *buf, size_t cap)
{
    uint32_t voices = 0u, resets = 0u, phase_err = 0u;
    uint32_t bufs = 0u, bufret = 0u, buffull = 0u;
    uint64_t calls = 0u, written = 0u, mix_total = 0u, mix_max = 0u;
    b04_audio_mix_stats(&voices, &calls, &written, &resets, &phase_err);
    b04_audio_mix_telemetry(&mix_total, &mix_max);
    b04_audio_buffer_stats(&bufs, &bufret, &buffull);
    snprintf(buf, cap,
             "AUDIO_OUT_STATS rate=%u frames=%u buffers=%u bytes=%u align_ok=%u"
             " submit_rc=0x%08x refills=%u append_bad=%u last_rc=0x%08x"
             " inflight=%u inflight_min=%u underruns=%u"
             " mix_blocks=%u mix_avg_us=%llu mix_max_us=%llu"
             " voices=%u dsbufs=%u dsretired=%u dsfull=%u"
             " written_frames=%llu resets=%u phase_err_frames=%u",
             (unsigned)B04_SW_AUDIO_RATE, (unsigned)B04_SW_AUDIO_FRAMES,
             (unsigned)B04_SW_AUDIO_BUFFERS, (unsigned)B04_SW_AUDIO_BYTES,
             g_audio_align_ok, g_audio_submit_rc, g_audio_refills,
             g_audio_refill_bad, g_audio_last_rc, g_audio_inflight,
             g_audio_inflight_min, g_audio_underruns, g_audio_mix_blocks,
             (unsigned long long)(g_audio_mix_blocks
                                      ? g_audio_mix_us_total / g_audio_mix_blocks
                                      : 0ull),
             (unsigned long long)g_audio_mix_us_max, voices,
             bufs, bufret, buffull,
             (unsigned long long)written, resets, phase_err);
}

static void b04_sw_audio_thread_fn(void *arg)
{
    (void)arg;
    static int16_t pcm[B04_SW_AUDIO_BUFFERS][B04_SW_AUDIO_FRAMES * 2u]
        __attribute__((aligned(0x1000)));
    static AudioOutBuffer bufs[B04_SW_AUDIO_BUFFERS];
    Result rc;
    u32 inflight = 0u;
    b04_p2_host_thread();
    /* PLANB-55 M4: where the kernel actually put this thread. */
    g_sw_core_audio = (uint32_t)svcGetCurrentProcessorNumber();
    fprintf(stderr,
            "SWITCH_AFFINITY thread=audio want_core=2 prio=0x20 actual_core=%u\n",
            (unsigned)g_sw_core_audio);
    fflush(stderr);
    {
        uint32_t ok = 1u;
        for (u32 i = 0; i < B04_SW_AUDIO_BUFFERS; ++i) {
            if ((((uintptr_t)pcm[i]) & 0xFFFu) != 0u) ok = 0u;
        }
        if ((sizeof(pcm[0]) & 0xFFFu) != 0u) ok = 0u;
        g_audio_align_ok = ok;
        fprintf(stderr,
                "AUDIO_ALIGN base=%08x stride=%u bytes=%u align=0x1000 ok=%u\n",
                (unsigned)(uintptr_t)pcm, (unsigned)sizeof(pcm[0]),
                (unsigned)B04_SW_AUDIO_BYTES, ok);
        fflush(stderr);
    }
    rc = audoutInitialize();
    if (R_FAILED(rc)) {
        fprintf(stderr, "AUDIO_OUT audoutInitialize failed rc=0x%08x\n", (unsigned)rc);
        return;
    }
    rc = audoutStartAudioOut();
    if (R_FAILED(rc)) {
        fprintf(stderr, "AUDIO_OUT audoutStartAudioOut failed rc=0x%08x\n", (unsigned)rc);
        audoutExit();
        return;
    }
    const u32 out_rate = audoutGetSampleRate();
    const u32 rate = out_rate ? out_rate : B04_SW_AUDIO_RATE;
    memset(bufs, 0, sizeof(bufs));
    for (u32 i = 0; i < B04_SW_AUDIO_BUFFERS; ++i) {
        uint64_t t0 = armGetSystemTick();
        b04_audio_mix_stereo_s16(pcm[i], B04_SW_AUDIO_FRAMES, rate);
        {
            uint64_t mix_ticks = armGetSystemTick() - t0;
            uint64_t us = b04_sw_ticks_to_us(mix_ticks);
            g_audio_mix_us_total += us;
            if (us > g_audio_mix_us_max) g_audio_mix_us_max = us;
            ++g_audio_mix_blocks;
            if (m15_enabled()) {
                m15_phase_accum(M15_PH_AUDIO_MIX, mix_ticks, 1u);
            }
        }
        bufs[i].next = NULL;
        bufs[i].buffer = pcm[i];
        bufs[i].buffer_size = sizeof(pcm[i]);
        bufs[i].data_size = sizeof(pcm[i]);
        bufs[i].data_offset = 0;
        {
            uint64_t t_app = m15_enabled() ? armGetSystemTick() : 0u;
            rc = audoutAppendAudioOutBuffer(&bufs[i]);
            if (t_app != 0u) {
                m15_phase_accum(M15_PH_AUDIO_APPEND,
                                armGetSystemTick() - t_app, 1u);
            }
        }
        g_audio_last_rc = (uint32_t)rc;
        if (i == 0u) g_audio_submit_rc = (uint32_t)rc;
        if (R_FAILED(rc)) {
            ++g_audio_refill_bad;
            fprintf(stderr, "AUDIO_OUT audoutAppendAudioOutBuffer[%u] failed rc=0x%08x\n",
                    (unsigned)i, (unsigned)rc);
        } else {
            ++inflight;
        }
        g_audio_inflight = inflight;
        if (inflight < g_audio_inflight_min) g_audio_inflight_min = inflight;
    }
    g_sw_audio_ready = 1;
    fprintf(stderr, "AUDIO_OUT audout started rate=%u frames=%u buffers=%u bytes=%u submit_rc=0x%08x\n",
            (unsigned)rate, (unsigned)B04_SW_AUDIO_FRAMES,
            (unsigned)B04_SW_AUDIO_BUFFERS, (unsigned)B04_SW_AUDIO_BYTES,
            g_audio_submit_rc);
    while (!g_sw_audio_stop) {
        AudioOutBuffer *released = NULL;
        u32 count = 0;
        uint64_t t_wait = m15_enabled() ? armGetSystemTick() : 0u;
        /* 100 ms timeout keeps the shutdown check responsive. */
        rc = audoutWaitPlayFinish(&released, &count, 100000000ULL);
        if (t_wait != 0u) {
            m15_phase_accum(M15_PH_AUDIO_WAIT,
                            armGetSystemTick() - t_wait, 1u);
        }
        if (R_FAILED(rc)) {
            /* No buffer completed in 100 ms: the device is starving.  The
             * mixer keeps its phase, so the next fill is still continuous;
             * the count is what tells the report how often it happened. */
            ++g_audio_underruns;
            g_audio_last_rc = (uint32_t)rc;
            if (m15_enabled()) {
                m15_audio_stat(g_audio_underruns, g_audio_refill_bad,
                               g_audio_refills, inflight);
            }
            continue;
        }
        if (count > inflight) count = inflight;
        inflight -= count;
        g_audio_inflight = inflight;
        if (inflight < g_audio_inflight_min) g_audio_inflight_min = inflight;
        for (u32 i = 0; i < count && released != NULL; ++i) {
            AudioOutBuffer *b = released;
            released = b->next;
            int16_t *dst = (int16_t *)b->buffer;
            if (dst == NULL || b->buffer_size < B04_SW_AUDIO_FRAMES * 4u) continue;
            {
                static uint64_t t_prev_refill;
                uint64_t now = armGetSystemTick();
                if (m15_enabled() && t_prev_refill != 0u && now > t_prev_refill) {
                    m15_phase_accum(M15_PH_AUDIO_PERIOD,
                                    now - t_prev_refill, 1u);
                }
                t_prev_refill = now;
            }
            uint64_t t0 = armGetSystemTick();
            b04_audio_mix_stereo_s16(dst, B04_SW_AUDIO_FRAMES, rate);
            {
                uint64_t mix_ticks = armGetSystemTick() - t0;
                uint64_t us = b04_sw_ticks_to_us(mix_ticks);
                g_audio_mix_us_total += us;
                if (us > g_audio_mix_us_max) g_audio_mix_us_max = us;
                ++g_audio_mix_blocks;
                if (m15_enabled()) {
                    m15_phase_accum(M15_PH_AUDIO_MIX, mix_ticks, 1u);
                }
            }
            b->data_size = B04_SW_AUDIO_FRAMES * 4u;
            b->data_offset = 0;
            b->next = NULL;
            {
                uint64_t t_app = m15_enabled() ? armGetSystemTick() : 0u;
                rc = audoutAppendAudioOutBuffer(b);
                if (t_app != 0u) {
                    m15_phase_accum(M15_PH_AUDIO_APPEND,
                                    armGetSystemTick() - t_app, 1u);
                }
            }
            g_audio_last_rc = (uint32_t)rc;
            ++g_audio_refills;
            if (R_FAILED(rc)) {
                ++g_audio_refill_bad;
            } else {
                ++inflight;
            }
            g_audio_inflight = inflight;
            if (inflight < g_audio_inflight_min) g_audio_inflight_min = inflight;
        }
        if (m15_enabled()) {
            m15_audio_stat(g_audio_underruns, g_audio_refill_bad,
                           g_audio_refills, inflight);
        }
    }
    audoutStopAudioOut();
    audoutExit();
    g_sw_audio_ready = 0;
    fprintf(stderr, "AUDIO_OUT audout stopped\n");
}

static void b04_sw_audio_start(void)
{
    if (!g_sw_audio_stop) return;
    g_sw_audio_stop = 0;
    /* PLANB-55 M4: the audout thread is the only host thread that mixes the
     * guest's voices every fill.  It lived at 0x2C on "any core", i.e. it was
     * competing with the guest threads on core 0: `audio_mix` cost 18.95 s of
     * Segment 1 in the M0 baseline because every mix block was preempted by
     * guest work.  Pin it to core 2 at 0x20, with a clean -2 fallback. */
    Result rc = threadCreate(&g_sw_audio_thread, b04_sw_audio_thread_fn, NULL,
                             g_sw_audio_stack, sizeof(g_sw_audio_stack),
                             0x20, 2);
    if (R_FAILED(rc)) {
        fprintf(stderr,
                "AUDIO_OUT_AFFINITY want_core=2 create_rc=0x%08x fallback_cpuid=-2\n",
                (unsigned)rc);
        rc = threadCreate(&g_sw_audio_thread, b04_sw_audio_thread_fn, NULL,
                          g_sw_audio_stack, sizeof(g_sw_audio_stack),
                          0x20, -2);
    }
    if (R_FAILED(rc)) {
        fprintf(stderr, "AUDIO_OUT threadCreate failed rc=0x%08x\n", (unsigned)rc);
        g_sw_audio_stop = 1;
        return;
    }
    rc = threadStart(&g_sw_audio_thread);
    if (R_FAILED(rc)) {
        fprintf(stderr, "AUDIO_OUT threadStart failed rc=0x%08x\n", (unsigned)rc);
        threadClose(&g_sw_audio_thread);
        g_sw_audio_stop = 1;
        return;
    }
    g_m15_audio_slot = m15_register_thread(M15_ROLE_AUDIO, 0,
                                           &g_sw_audio_thread);
}

static void b04_sw_audio_shutdown(void)
{
    if (g_sw_audio_stop) return;
    g_sw_audio_stop = 1;
    if (g_m15_audio_slot != 0) {
        m15_unregister_thread(g_m15_audio_slot);
        g_m15_audio_slot = 0;
    }
    threadWaitForExit(&g_sw_audio_thread);
    threadClose(&g_sw_audio_thread);
}

/* --- Switch ARM64 out-of-band watchdog -------------------------------------
 * The guest runs inside our own lifted C on the main thread; when a lifted
 * block writes through a bad guest pointer the emulator kills the process
 * before any C-side logging can happen.  This libnx thread lives outside the
 * guest and keeps emitting the last lifted-block PC of every guest thread, so
 * the crash site is already on the emulator's debug console.
 *
 * It also owns controller polling.  The engine only presents a frame when it
 * has something new to draw, and it waits for a click in between, so polling
 * the pad from the present path alone deadlocks: the player presses A, no
 * frame is presented, the press is never read.  Sampling the pad here runs
 * independently of the frame loop, exactly like a Win32 message queue. */
#define B04_SW_MON_PERIOD_MS 100u
#define B04_SW_MON_LIVE_EVERY 50u    /* 50 ticks x 100 ms = 5 s */

/* PLANB-54: is a "1 ms" guest sleep actually a 1 ms sleep?
 *
 * The sword-combat frame thread was measured sleeping inside its own 16 ms
 * frame-pacing poll loop and simply not coming back; whether that is the
 * emulator's timer or the guest scheduler deciding not to run the woken thread
 * decides which layer to fix, so this thread answers it directly.  It runs at
 * priority 0x1E on core 3 -- higher than the guest threads' 0x2C and away from
 * the presenter/monitor core 2 -- and does nothing but sleep 1 ms and measure
 * how long the sleep really took.  `over` counts the sleeps that took more than
 * 4 ms, so a single collapsed tick (the 30 s gap the present thread showed) is
 * impossible to miss.  It costs one wakeup per millisecond on one core. */
static Thread g_sw_sched_thread;
static volatile int g_sw_sched_stop = 0;
static volatile uint64_t g_sw_sched_n, g_sw_sched_max_ms, g_sw_sched_over;
static volatile uint64_t g_sw_sched_sum_ms;
static __attribute__((aligned(0x1000))) unsigned char g_sw_sched_stack[0x10000];

static void b04_sw_sched_thread_fn(void *arg)
{
    (void)arg;
    b04_p2_host_thread();
    while (!g_sw_sched_stop) {
        uint64_t t0 = b04_sw_now_ms();
        svcSleepThread(1000000ull);
        {
            uint64_t d = b04_sw_now_ms() - t0;
            ++g_sw_sched_n;
            g_sw_sched_sum_ms += d;
            if (d > g_sw_sched_max_ms) g_sw_sched_max_ms = d;
            if (d > 4u) ++g_sw_sched_over;
        }
    }
}

static void b04_sw_sched_start(void)
{
    Result rc = threadCreate(&g_sw_sched_thread, b04_sw_sched_thread_fn, NULL,
                             g_sw_sched_stack, sizeof(g_sw_sched_stack), 0x1E, 3);
    if (R_FAILED(rc)) {
        fprintf(stderr, "SCHED threadCreate failed rc=0x%08x\n", (unsigned)rc);
        return;
    }
    rc = threadStart(&g_sw_sched_thread);
    if (R_FAILED(rc)) {
        fprintf(stderr, "SCHED threadStart failed rc=0x%08x\n", (unsigned)rc);
        threadClose(&g_sw_sched_thread);
        return;
    }
    g_m15_sched_slot = m15_register_thread(M15_ROLE_SCHED, 0,
                                           &g_sw_sched_thread);
}

static Thread g_sw_mon_thread;
static volatile int g_sw_mon_stop = 0;
/* PLANB-50: the monitor thread's LIVE line used to blow an 0x8000 stack on
 * Ryujinx (host stack overflow seen as an unmapped store).  0x20000 gives the
 * same headroom the worker threads already have. */
static __attribute__((aligned(0x1000))) unsigned char g_sw_mon_stack[0x20000];

/* Opt-in scripted advance for automated verification: with
 * sdmc:/muramasa/b04-autoadvance.txt holding "period_ms,x,y[,hold_ms]" this
 * thread clicks the same guest input path a player drives.  No file, no
 * synthetic input. */
static int g_sw_auto_on = 0;
static uint32_t g_sw_auto_period = 2000u;
static uint32_t g_sw_auto_hold = 120u;
static int32_t g_sw_auto_x = 512;
static int32_t g_sw_auto_y = 288;
static uint32_t g_sw_auto_count = 0u;
static int g_sw_auto_down = 0;
static uint64_t g_sw_auto_next_ms = 0u;
static uint64_t g_sw_auto_release_ms = 0u;

static uint64_t b04_sw_now_ms(void)
{
    return armGetSystemTick() / 19200ull;
}

/* Boot stages: one line each, so a run's progress can be read off the emulator
 * console without the per-instruction diagnostics that used to make it slow. */
static void b04_sw_stage(const char *name)
{
    if (g_sw_boot_ms == 0u) g_sw_boot_ms = b04_sw_now_ms();
    fprintf(stderr, "SWITCH_STAGE t_ms=%" PRIu64 " stage=%s\n",
            b04_sw_now_ms() - g_sw_boot_ms, name);
    fflush(stderr);
}

static void b04_sw_autoadvance_load(void)
{
    FILE *f = fopen("sdmc:/muramasa/b04-autoadvance.txt", "rb");
    char buf[128];
    size_t n;
    long v[4] = {0, 0, 0, 0};
    int got = 0;
    const char *p;
    if (f == NULL) return;
    n = fread(buf, 1u, sizeof(buf) - 1u, f);
    fclose(f);
    buf[n] = 0;
    p = buf;
    while (got < 4 && *p != 0) {
        char *end = NULL;
        long t = strtol(p, &end, 0);
        if (end == p) break;
        v[got++] = t;
        p = end;
        if (*p == ',') ++p; else break;
    }
    if (got < 3) {
        fprintf(stderr, "AUTOADVANCE_BAD file=sdmc:/muramasa/b04-autoadvance.txt\n");
        return;
    }
    if (v[0] >= 200 && v[0] <= 60000) g_sw_auto_period = (uint32_t)v[0];
    if (v[1] >= 0 && v[1] < 1024) g_sw_auto_x = (int32_t)v[1];
    if (v[2] >= 0 && v[2] < 576) g_sw_auto_y = (int32_t)v[2];
    if (got >= 4 && v[3] >= 20 && v[3] <= 2000) g_sw_auto_hold = (uint32_t)v[3];
    g_sw_auto_on = 1;
    g_sw_auto_next_ms = b04_sw_now_ms() + g_sw_auto_period;
    fprintf(stderr, "AUTOADVANCE_ON period=%u x=%d y=%d hold=%u\n",
            g_sw_auto_period, g_sw_auto_x, g_sw_auto_y, g_sw_auto_hold);
}

static void b04_sw_autoadvance_tick(void)
{
    uint64_t now;
    if (!g_sw_auto_on) return;
    now = b04_sw_now_ms();
    if (b04_t26_route_stop_requested()) {
        if (g_sw_auto_down && now >= g_sw_auto_release_ms) {
            g_sw_auto_down = 0;
            b04_input_mouse_button(0, 0, g_sw_auto_x, g_sw_auto_y);
        }
        return;
    }
    if (g_sw_auto_down) {
        if (now < g_sw_auto_release_ms) return;
        g_sw_auto_down = 0;
        b04_input_mouse_button(0, 0, g_sw_auto_x, g_sw_auto_y);
        return;
    }
    if (now < g_sw_auto_next_ms) return;
    g_sw_auto_next_ms = now + g_sw_auto_period;
    g_sw_auto_release_ms = now + g_sw_auto_hold;
    g_sw_auto_down = 1;
    ++g_sw_auto_count;
    if (g_sw_auto_count <= 5u || (g_sw_auto_count % 20u) == 0u) {
        fprintf(stderr, "AUTOADVANCE n=%u x=%d y=%d frames=%u\n",
                g_sw_auto_count, g_sw_auto_x, g_sw_auto_y,
                b04_frame_count());
    }
    b04_input_mouse_button(0, 1, g_sw_auto_x, g_sw_auto_y);
}

/* Runs on the guest's main thread from inside the blocking GetMessageA wait.
 * PLANB-55: the pad/touch sampler is a dedicated 60 Hz host thread now, so
 * this only drives the opt-in scripted auto-advance.  Keeping one sampler is
 * what removes the lost-edge / libnx-mutex risk the old two-caller design
 * had on real hardware. */
void b04_host_input_pump(void)
{
    static uint64_t last_poll_ms = 0u;
    uint64_t now = b04_sw_now_ms();
    if (now - last_poll_ms < 16u) return;
    last_poll_ms = now;
    b04_sw_autoadvance_tick();
}

/* PLANB-56: milliseconds until the scripted auto-advance needs the message
 * pump again (0xFFFFFFFF when it is not armed).  The GetMessageA condvar wait
 * turns this into its slice: an idle pump sleeps for the full 100 ms slice,
 * while an armed scripted click still fires on time. */
uint32_t b04_host_input_next_due_ms(void)
{
    uint64_t now;
    if (!g_sw_auto_on) return 0xFFFFFFFFu;
    if (b04_t26_route_stop_requested()) return 0xFFFFFFFFu;
    now = b04_sw_now_ms();
    if (g_sw_auto_down) {
        return (g_sw_auto_release_ms > now)
                   ? (uint32_t)(g_sw_auto_release_ms - now) : 0u;
    }
    return (g_sw_auto_next_ms > now) ? (uint32_t)(g_sw_auto_next_ms - now) : 0u;
}

#include "s13_monitor.inc"

static void b04_sw_mon_thread_fn(void *arg)
{
    unsigned tick = 0u;
    (void)arg;
    b04_p2_host_thread();
    g_sw_core_mon = (uint32_t)svcGetCurrentProcessorNumber();
    fprintf(stderr,
            "SWITCH_AFFINITY thread=monitor want_core=%d prio=0x%02X"
            " actual_core=%u\n",
            s13.core,(unsigned)s13.priority,(unsigned)g_sw_core_mon);
    fflush(stderr);
    extern void b04_t24_flush(void);
    extern void b04_t25_flush(void);
    window_open();
    b04_sw_autoadvance_load();
    while (!g_sw_mon_stop) {
        S13Flush *s13_time=s13_open();
        if ((tick%10u)==0u) { window_flush(); b04_t24_flush(); b04_t25_flush(); }
        b04_t26_audio_snapshot(g_audio_underruns, g_audio_refill_bad,
                               g_audio_inflight, g_audio_mix_us_max);
        if ((tick%5u)==0u) {
#ifdef B04_GPU
            b04_s11_m9_drain();
#endif
            b04_t26_flush();
            if (b04_t39_real_mode != 0) b04_t39_real_snapshot_emit(0);
        }
        if(s13_time)s13_time->mid=armGetSystemTick();
        if (b04_t26_route_done()) {
#ifdef B04_GPU
            b04_s11_m9_finish();
#endif
            b04_t26_finish();
            s13_dump();
            if (b04_t39_real_mode != 0) b04_t39_real_snapshot_emit(1);
            window_flush(); b04_t24_flush(); b04_t25_flush();
            fflush(NULL);
            svcExitProcess();
        }
        if (t08_event_present || t08_audit) t08_drain();
        if ((tick % B04_SW_MON_LIVE_EVERY) == 0u) {
            char line[2048];
            int n = b04_live_format(line, sizeof(line));
            if (n > 0) {
                /* One write per line: the milestone filter in _write_r()
                 * assembles it and costs a single svcOutputDebugString. */
                fprintf(stderr, "%.*s", n, line);
                fputc(10, stderr);
                fflush(stderr);
                /* PLANB-50 B4: same line into the SD-card evidence file. */
                if ((size_t)n < sizeof(line)) line[n] = 0;
                b04_sw_evidence(line);
            }
            /* PLANB-53 Batch 2: render-gate provenance (0x534818).  Short
             * enough to survive the 1024-byte milestone buffer whole. */
            n = b04_gate_format(line, sizeof(line));
            if (n > 0) {
                fprintf(stderr, "%.*s", n, line);
                fputc(10, stderr);
                fflush(stderr);
                if ((size_t)n < sizeof(line)) line[n] = 0;
                b04_sw_evidence(line);
            }
            /* PLANB-54: the scheduler watchdog's own numbers, reset per tick so
             * each line describes this 5 s window and not the whole run. */
            {
                uint64_t n = 0u, mx = 0u, over = 0u, sum = 0u;
                n = g_sw_sched_n; g_sw_sched_n = 0u;
                mx = g_sw_sched_max_ms; g_sw_sched_max_ms = 0u;
                over = g_sw_sched_over; g_sw_sched_over = 0u;
                sum = g_sw_sched_sum_ms; g_sw_sched_sum_ms = 0u;
                n = n;
                fprintf(stderr,
                        "SCHED n=%llu avg_ms=%.2f max_ms=%llu over4=%llu\n",
                        (unsigned long long)n,
                        n != 0u ? (double)sum / (double)n : 0.0,
                        (unsigned long long)mx, (unsigned long long)over);
                fflush(stderr);
            }
            /* PLANB-50 B3b: blitter coverage next to LIVE, same 5 s tick. */
            b04_m16_report("monitor");
            b04_natimg_report("monitor");
            b04_t04_report("monitor");
            /* PLANB-56: condition-variable wait engine counters (waits,
             * wakes, timeouts, per-thread waits) next to the polling counters
             * on the GATE line. */
            b04_sync_cv_report("monitor");
            b04_t08_report();
            n = b04_blit_format(line, sizeof(line));
            if (n > 0) {
                fprintf(stderr, "%.*s", n, line);
                fputc(10, stderr);
                fflush(stderr);
                if ((size_t)n < sizeof(line)) line[n] = 0;
                b04_sw_evidence(line);
            }
            /* PLANB-55 M1: compact audout + mixer telemetry (submit/refill
             * rc, queue depth, underruns, worst mix time, write-phase
             * resets and continuity error). */
            b04_sw_audio_stats_line(line, sizeof(line));
            fprintf(stderr, "%s\n", line);
            fflush(stderr);
            b04_sw_evidence(line);
            /* PLANB-55 M1: the input chain in one line, so a real-hardware
             * run can tell "no pad connected" from "edge posted but not
             * consumed" without a debugger. */
            snprintf(line, sizeof(line),
                     "SWITCH_AFFINITY presenter=%u(want1) audio=%u(want2)"
                     " guest=%u(want0) monitor=%u audio_prio=0x20 guest_prio=0x3B",
                     (unsigned)g_sw_core_present, (unsigned)g_sw_core_audio,
                     (unsigned)b04_diag_guest_core, (unsigned)g_sw_core_mon);
            fprintf(stderr, "%s\n", line);
            fflush(stderr);
            b04_sw_evidence(line);
            snprintf(line, sizeof(line),
                     "PAD_STATS style=%llx connected=%d touch=%d cursor=%d,%d"
                     " visible=%d posts=%u consumes=%u",
                     (unsigned long long)g_sw_pad_style,
                     (g_sw_pad_style != 0u) ? 1 : 0,
                     g_sw_touch_ready, (int)g_sw_cursor_x, (int)g_sw_cursor_y,
                     b04_sw_cursor_visible_at(b04_sw_now_ms()) ? 1 : 0,
                     b04_input_pad_post_count(), b04_input_pad_consume_count());
            fprintf(stderr, "%s\n", line);
            fflush(stderr);
            b04_sw_evidence(line);
        }
        /* PLANB-55: the dedicated input thread samples pad + touch at 60 Hz;
         * the monitor no longer races it for the edge state. */
        if ((tick % 3u) == 0u) {
            b04_sw_ovl_draw(tick / 3u, b04_sw_now_ms() - g_sw_boot_ms);
        }
        /* PLANB-52 Step 3: a finished B04_P52W window is handed over here, on
         * this host thread, never on the guest thread that sampled it. */
        if ((tick % 2u) == 0u) {
            b04_p52w_flush_text();
        }
        s13_close(s13_time);
        ++tick;
        {
            static int play_prof = -1;
            /* Optional T24 attribution. Preserve unbucketed script PCs,
             * including samples that the 64-key PLAY_PROF table loses. */
            static FILE *pc_log;
            static unsigned pc_total;
            static uint32_t prof_pc[3][64], prof_cnt[3][64];
            static unsigned prof_ticks;
            if (play_prof < 0) {
                FILE *pf = fopen("sdmc:/muramasa/b04-play-prof.txt", "rb");
                if (pf) {
                    fclose(pf); play_prof = 1;
                    FILE *trace=fopen("sdmc:/muramasa/b04-t24-trace.txt","rb");
                    if (trace) {
                        fclose(trace);
                        pc_log=fopen("sdmc:/muramasa/b04-t24-pc.csv","wx");
                        if (pc_log) fprintf(pc_log,"tick,pc\n");
                    }
                }
                else play_prof = 0;
            }
            if (play_prof) {
                extern volatile uint32_t b04_live_pc[];
                const unsigned tids[3] = {2u, 3u, 4u};
                unsigned steps = B04_SW_MON_PERIOD_MS / 2u;
                if (steps < 1u) steps = 1u;
                for (unsigned s = 0u; s < steps; ++s) {
                    svcSleepThread(2000000ull);
                    for (unsigned ti = 0u; ti < 3u; ++ti) {
                        uint32_t pc = b04_live_pc[tids[ti]];
                        if (ti==1u && pc_log && pc_total<150000u) {
                            fprintf(pc_log,"%" PRIu64 ",%u\n",armGetSystemTick(),pc);
                            ++pc_total;
                        }
                        if (!pc) continue;
                        unsigned slot = 64u;
                        for (unsigned j = 0u; j < 64u; ++j) {
                            if (prof_pc[ti][j] == pc) { slot = j; break; }
                            if (prof_pc[ti][j] == 0u && slot == 64u) slot = j;
                        }
                        if (slot < 64u) { prof_pc[ti][slot] = pc; ++prof_cnt[ti][slot]; }
                    }
                }
                if (++prof_ticks >= 25u) { /* every ~5 seconds */
                    prof_ticks = 0u;
                    if (pc_log && (fflush(pc_log) || ferror(pc_log) || pc_total>=150000u)) {
                        b04_sw_evidence("T24 PC write_failed_or_full");
                        fclose(pc_log); pc_log=NULL;
                    }
                    for (unsigned ti = 0u; ti < 3u; ++ti) {
                        char pbuf[256];
                        int pos = snprintf(pbuf, sizeof(pbuf), "PLAY_PROF f=%u tid=%u",
                                           b04_frame_count(), tids[ti]);
                        for (unsigned top = 0u; top < 6u && pos < (int)sizeof(pbuf) - 24; ++top) {
                            unsigned bi = 64u, bc = 0u;
                            for (unsigned j = 0u; j < 64u; ++j) {
                                if (prof_cnt[ti][j] > bc) { bc = prof_cnt[ti][j]; bi = j; }
                            }
                            if (bi == 64u || bc == 0u) break;
                            pos += snprintf(pbuf + pos, sizeof(pbuf) - (size_t)pos,
                                            " %08x:%u", prof_pc[ti][bi], bc);
                            prof_cnt[ti][bi] = 0u;
                        }
                        b04_sw_evidence(pbuf);
                        memset(prof_pc[ti], 0, sizeof(prof_pc[ti]));
                        memset(prof_cnt[ti], 0, sizeof(prof_cnt[ti]));
                    }
                }
            } else if (b04_t26_trace_enabled()) {
                unsigned s, tid;
                unsigned count=s13.probe?50u:10u;
                for (s = 0u; s < count; ++s) {
                    svcSleepThread(s13.probe?2000000ull:10000000ull);
                    s13_sample();
                    if(s13.probe && (s%5u)!=4u)continue;
                    for (tid = 0u; tid < 8u; ++tid)
                        b04_t26_sample_pc(tid, b04_live_pc[tid]);
                }
            } else {
                svcSleepThread((uint64_t)B04_SW_MON_PERIOD_MS * 1000000ull);
            }
        }
    }
    b04_t26_finish();
}

static void b04_sw_mon_start(void)
{
    /* Priority 0x1C is *higher* than the guest threads' 0x2C (libnx: lower
     * number wins).  At 0x2C the watchdog was starved by the guest's spinning
     * workers and only managed one tick every 10-80 s. */
    s13_init();
    Result rc = threadCreate(&g_sw_mon_thread, b04_sw_mon_thread_fn, NULL,
                             g_sw_mon_stack, sizeof(g_sw_mon_stack), s13.priority, s13.core);
    if(R_FAILED(rc) && s13.core>=0){
        s13.fallback=1;
        s13.core=-2;
        s13.priority=0x1c;
        rc=threadCreate(&g_sw_mon_thread,b04_sw_mon_thread_fn,NULL,
                        g_sw_mon_stack,sizeof(g_sw_mon_stack),s13.priority,s13.core);
    }
    if (R_FAILED(rc)) {
        fprintf(stderr, "MON threadCreate failed rc=0x%08x\n", (unsigned)rc);
        return;
    }
    rc = threadStart(&g_sw_mon_thread);
    if (R_FAILED(rc)) {
        fprintf(stderr, "MON threadStart failed rc=0x%08x\n", (unsigned)rc);
        threadClose(&g_sw_mon_thread);
        return;
    }
    g_m15_mon_slot = m15_register_thread(M15_ROLE_MONITOR, 0,
                                         &g_sw_mon_thread);
}

static void b04_sw_mon_stop(void)
{
    g_sw_mon_stop = 1;
    if (g_m15_mon_slot != 0) {
        m15_unregister_thread(g_m15_mon_slot);
        g_m15_mon_slot = 0;
    }
    threadWaitForExit(&g_sw_mon_thread);
    threadClose(&g_sw_mon_thread);
}

static uint32_t load_dword(uint32_t va)
{
    uint32_t value;
    memcpy(&value, guest_image + (va - B04_IMAGE_BASE), 4);
    return value;
}

/* PLANB-55 M1: if the usual sdmc:/muramasa directory has no .npa files, look
 * in sdmc:/switch/muramasa before giving up.  Many SD layouts keep homebrew
 * data next to the NRO (sdmc:/switch/muramasa) rather than at the card root. */
static int b04_sw_dir_has_npa(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int found = 0;
    if (d == NULL) return 0;
    while ((e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        if (n < 5u) continue;
        if (e->d_name[n - 4u] != '.') continue;
        if ((e->d_name[n - 3u] | 0x20) != 'n') continue;
        if ((e->d_name[n - 2u] | 0x20) != 'p') continue;
        if ((e->d_name[n - 1u] | 0x20) != 'a') continue;
        found = 1;
        break;
    }
    closedir(d);
    return found;
}

#ifdef __SWITCH__
#include "script_vm/runtime/t39_runtime.h"

static int b04_t39_switch_real_show(void *ctx, uint32_t text_id, const char *text)
{
    (void)ctx;
    char msg[192];
    snprintf(msg, sizeof(msg), "T39_ENGINE_SHOW id=%u text=%s", text_id, text ? text : "");
    b04_sw_evidence(msg);
    return 0;
}

static void b04_t39_boot_slice(void)
{
    /* Strictly gated opt-in synthetic selftest only; NEVER runs in real mode. */
    FILE *optf = fopen("sdmc:/muramasa/b04-t39-boot-selftest.txt", "rb");
    if (!optf) return;
    fclose(optf);

    char opt[32] = {0};
    FILE *mf = fopen("sdmc:/muramasa/b04-t39-mode.txt", "rb");
    if (mf) {
        if (fgets(opt, sizeof(opt), mf)) opt[strcspn(opt, "\r\n \t")] = '\0';
        fclose(mf);
    }
    T39Mode mode = t39_parse_mode(opt);
    if (mode == T39_MODE_OFF) {
        b04_sw_evidence("T39_SLICE tag=boot mode=off pre_ok=0 pre_fb=1 miss=0 mnt_err=0 native_steps=0 ref_scan=0 ref_eval=0 shadow_cmds=0 native_cmds=0 visible=0 waits=0 adv=0 vm_state=VM_OFF");
        return;
    }

    uint8_t *pack = NULL;
    size_t pack_len = 0u;
    FILE *pf = fopen("sdmc:/muramasa/b04-t39-pack.sp35", "rb");
    if (pf) {
        fseek(pf, 0, SEEK_END);
        long sz = ftell(pf);
        fseek(pf, 0, SEEK_SET);
        if (sz > 0 && (size_t)sz <= SP_MAX_BYTES) {
            pack = (uint8_t *)malloc((size_t)sz);
            if (pack && fread(pack, 1u, (size_t)sz, pf) == (size_t)sz) {
                pack_len = (size_t)sz;
            } else {
                free(pack);
                pack = NULL;
            }
        }
        fclose(pf);
    }

    T39Session ses;
    t39_session_init(&ses, mode, b04_t39_switch_real_show, NULL);
    ScriptRequirements req;
    memset(&req, 0, sizeof(req));
    req.encoding = 936u;
    req.rewrite_version = 1u;
    req.capabilities = SP_STATE | SP_TEXT | SP_INPUT;
    if (pack && pack_len >= SP_HEADER_SIZE) {
        memcpy(req.source_id, pack + 40u, 32u);
    }

    int ok = t39_session_mount(&ses, pack, pack_len, &req, 1u, 1u, 0x00438820u, 1u);
    if (ok) {
        enum VmState st = t39_session_run(&ses, 1u, 16u);
        if (st == VM_WAIT_INPUT) {
            (void)t39_session_run(&ses, 1u, 16u); /* confirm repeated step does not advance */
            (void)t39_session_advance(&ses, VM_DEFAULT_INPUT_MASK);
            (void)t39_session_run(&ses, 1u, 16u);
        }
    }
    char line[320];
    t39_format_report(&ses, "boot", line, sizeof(line));
    b04_sw_evidence(line);
    t39_session_close(&ses);
    free(pack);
}
#endif

int main(void)
{
    b04_p2_boot_entry(B04_BUILD_ID);
    g_sw_entry_ms = b04_sw_now_ms();
    setvbuf(stdout, NULL, _IONBF, 0);
    static B04Range ranges[16 + B04_MAX_PLATFORM_CALLS];
    size_t range_count = 0;
    uint32_t initial_cookie_lo, initial_cookie_hi;
    uint32_t cookie_before_lo, cookie_before_hi;
    uint32_t cookie_after_lo, cookie_after_hi;
    uint32_t saved_caller_ebp = 0;
    char path[128];
    char line[4096];
    FILE *out;

    memset(guest_image, 0, sizeof(guest_image));
    memset(guest_stack, 0, sizeof(guest_stack));
    memset(guest_teb, 0, sizeof(guest_teb));
    memset(guest_aux, 0, sizeof(guest_aux));
    g_sw_boot_ms = b04_sw_now_ms();
    b04_load_image(guest_image);
    memcpy(guest_teb, &(uint32_t){B04_INITIAL_FS0}, 4);
    {
        /* Default SD-card layout on console: game data in sdmc:/muramasa and
         * writable savedata in sdmc:/muramasa/savedata.  The directories are
         * created here (mkdir -p) so the first savedata write cannot fail on a
         * freshly formatted card. */
        const char *game_env = getenv("B04_GAME_ROOT");
        const char *save_env = getenv("B04_SAVE_ROOT");
        const char *game_root = (game_env && game_env[0]) ? game_env : "sdmc:/muramasa";
        const char *save_root = (save_env && save_env[0]) ? save_env : "sdmc:/muramasa/savedata";
        if (!(game_env && game_env[0]) && !b04_sw_dir_has_npa(game_root)) {
            if (b04_sw_dir_has_npa("sdmc:/switch/muramasa")) {
                game_root = "sdmc:/switch/muramasa";
                save_root = "sdmc:/switch/muramasa/savedata";
                fprintf(stderr, "SWITCH_ROOTS fallback=1 reason=no_npa_in_sdmc_muramasa\n");
                fflush(stderr);
            }
        }
        b04_switch_mkdir_p(game_root);
        b04_switch_mkdir_p(save_root);
        /* PLANB-50 B3a: opt-in guest-frame capture on the console.  The Win64
         * evidence path is env-driven (B04_DUMP_FRAMES_DIR) and libnx has no
         * environment, so a marker file opts in and b04_maybe_dump_bmp() writes
         * to sdmc:/muramasa/frames.  Without the marker nothing is created. */
        {
            FILE *mark = fopen("sdmc:/muramasa/b04-framedump.txt", "rb");
            if (mark != NULL) {
                fclose(mark);
                b04_switch_mkdir_p("sdmc:/muramasa/frames");
                fprintf(stderr, "SWITCH_FRAMEDUMP dir=sdmc:/muramasa/frames max=64\n");
                fflush(stderr);
            }
        }
        fprintf(stderr, "SWITCH_ROOTS game=%s (%s) save=%s (%s)\n",
                game_root, (game_env && game_env[0]) ? "B04_GAME_ROOT" : "default",
                save_root, (save_env && save_env[0]) ? "B04_SAVE_ROOT" : "default");
        fflush(stderr);
        /* Establish that Ryujinx 1.4.0's GetThreadName() can only ever see an
         * empty name (see b04_nx_tls_name_guard). */
        b04_nx_tls_name_guard_report();
        b04_sw_stage("image_loaded");
        /* PLANB-M15-1: opt-in collector.  Missing/illegal sdmc:/muramasa/
         * b04-m15-1.txt leaves it completely off: no sampler thread, no ring
         * buffer, no calibration, no change to any existing output. */
        m15_init("sdmc:/muramasa");
        /* PLANB-49 T6: bring the display up before the long boot script
         * phase so the console shows the loading screen instead of a black
         * panel for minutes.  b04_host_present_frame() re-asserts this and
         * latches g_sw_fb_game_owns the moment the engine has a real frame. */
#ifdef B04_GPU
        b04_s11_m9_init();
        sw_gpu=b04_gpu_init(arrow);
        if (!sw_gpu) b04_m10_init_cpu();   /* M10 capture without deko3d */
        if (!sw_gpu)
#endif
        b04_sw_fb_ensure();
        /* PLANB-55 M1: padConfigureInput + padInitializeDefault +
         * hidInitializeTouchScreen run here, on the main thread, before the
         * presenter/audio/monitor/input threads exist. */
        b04_sw_input_init();
        b04_sw_pad_report();
#ifdef B04_GPU
        if (sw_gpu) {
            sw_publish_cursor();
            b04_sw_present_start();
            if (!sw_pres_started) {
                b04_gpu_exit();
                sw_gpu=false;
                b04_sw_fb_ensure();
            }
        }
#endif
        b04_sw_ovl_draw(0u, b04_sw_now_ms() - g_sw_boot_ms);
    }

    snprintf(path, sizeof(path), "sdmc:/switch/b04-postinit-%016" PRIx64 ".jsonl",
             (uint64_t)armGetSystemTick());
    out = fopen(path, "w");

    Result time_rc = timeInitialize();
    if (R_FAILED(time_rc)) {
        snprintf(line, sizeof(line),
                 "{\"platform\":\"switch-arm64\",\"case\":\"setup_failure\","
                 "\"what\":\"timeInitialize\",\"result\":\"0x%08" PRIx32 "\"}\n",
                 (uint32_t)time_rc);
        emit_line(out, line);
        if (out) fclose(out);
#ifdef B04_GPU
        b04_sw_present_stop();
        b04_gpu_exit();
#endif
        printf("MURAMASA_B04_POSTINIT_FAILED\n");
        return 1;
    }

    initial_cookie_lo = load_dword(B04_COOKIE_VA);
    initial_cookie_hi = load_dword(B04_COOKIE_VA + 4u);
    cookie_before_lo = initial_cookie_lo;
    cookie_before_hi = initial_cookie_hi;

    ranges[range_count++] = (B04Range){
        B04_COOKIE_VA,
        guest_image + (B04_COOKIE_VA - B04_IMAGE_BASE),
        B04_COOKIE_SIZE, 1, "pe_cookie"
    };
    for (unsigned i = 0; i < b04_import_binding_count; ++i) {
        uint32_t slot = b04_import_bindings[i].iat_slot;
        ranges[range_count++] = (B04Range){
            slot, guest_image + (slot - B04_IMAGE_BASE), 4, 0, "pe_iat_slot"
        };
    }
    for (unsigned i = 0; i < b04_extra_slot_count; ++i) {
        uint32_t slot = b04_extra_slot_vas[i];
        ranges[range_count++] = (B04Range){
            slot, guest_image + (slot - B04_IMAGE_BASE), 4, 0, "pe_iat_slot"
        };
    }
    ranges[range_count++] = (B04Range){
        B04_PE_HEADER_VA, guest_image + (B04_PE_HEADER_VA - B04_IMAGE_BASE),
        B04_PE_HEADER_SIZE, 0, "pe_header"
    };
    /* Generic PE section mappings: whole read-only .rdata and .rsrc raw
     * images, and the complete writable .data image including BSS. */
    ranges[range_count++] = (B04Range){
        B04_TEXT_VA, guest_image + (B04_TEXT_VA - B04_IMAGE_BASE),
        B04_TEXT_SIZE, 0, "pe_text"
    };
    ranges[range_count++] = (B04Range){
        B04_RDATA_VA, guest_image + (B04_RDATA_VA - B04_IMAGE_BASE),
        B04_RDATA_SIZE, 0, "pe_rdata"
    };
    ranges[range_count++] = (B04Range){
        B04_RSRC_VA, guest_image + (B04_RSRC_VA - B04_IMAGE_BASE),
        B04_RSRC_SIZE, 0, "pe_rsrc"
    };
    ranges[range_count++] = (B04Range){
        B04_DATA_BASE, guest_image + (B04_DATA_BASE - B04_IMAGE_BASE),
        B04_DATA_SIZE, 1, "pe_data_bss"
    };
    ranges[range_count++] = (B04Range){
        B04_STACK_BASE, guest_stack, B04_STACK_SIZE, 1, "private_stack"
    };
    ranges[range_count++] = (B04Range){
        B04_TEB_BASE, guest_teb, B04_TEB_SIZE, 1, "private_teb"
    };
    ranges[range_count++] = (B04Range){
        B04_AUX_BASE, guest_aux, B04_AUX_SIZE, 1, "guest_aux"
    };

    snprintf(line, sizeof(line),
             "{\"platform\":\"switch-arm64\",\"run_id\":\"B04-initptd-01\","
             "\"entry\":\"0x%08" PRIx32 "\",\"entry_bytes_sha256\":\"%s\","
             "\"image_base\":\"0x%08" PRIx32 "\",\"image_size\":%u,"
             "\"cookie_va\":\"0x%08" PRIx32 "\",\"cookie_size\":%u,"
             "\"cookie_initial_lo\":\"0x%08" PRIx32 "\","
             "\"cookie_initial_hi\":\"0x%08" PRIx32 "\","
             "\"stack_base\":\"0x%08" PRIx32 "\",\"stack_size\":%u,"
             "\"teb_base\":\"0x%08" PRIx32 "\",\"teb_size\":%u,"
             "\"initial_fs0\":\"0x%08" PRIx32 "\","
             "\"guest_heap_base\":\"0x%08" PRIx32 "\",\"guest_heap_size\":%u,"
             "\"initial_esp\":\"0x%08" PRIx32 "\",\"initial_ebp\":\"0x%08" PRIx32 "\","
             "\"binding_count\":%u,\"ranges\":%u}\n",
             (uint32_t)B04_ENTRY_VA, B04_ENTRY_BYTES_SHA256,
             (uint32_t)B04_IMAGE_BASE, (unsigned)B04_IMAGE_SIZE,
             (uint32_t)B04_COOKIE_VA, (unsigned)B04_COOKIE_SIZE,
             initial_cookie_lo, initial_cookie_hi,
             (uint32_t)B04_STACK_BASE, (unsigned)B04_STACK_SIZE,
             (uint32_t)B04_TEB_BASE, (unsigned)B04_TEB_SIZE,
             (uint32_t)B04_INITIAL_FS0,
             (uint32_t)B04_GUEST_HEAP_BASE, (unsigned)B04_GUEST_HEAP_SIZE,
             (uint32_t)B04_STACK_TOP, (uint32_t)B04_INITIAL_EBP,
             b04_import_binding_count, (unsigned)range_count);
    emit_line(out, line);

    {
        const B04GuestWindowsProfile *prof = b04_guest_windows_profile();
        snprintf(line, sizeof(line),
                 "{\"platform\":\"switch-arm64\",\"event\":\"version_reference\","
                 "\"identity\":\"explicit guest Windows compatibility profile\","
                 "\"guest_profile\":{\"name\":\"%s\",\"source\":\"%s\","
                 "\"major\":%u,\"minor\":%u,\"build\":%u,\"platform\":%u}}\n",
                 prof->name, prof->source, prof->major, prof->minor,
                 prof->build, prof->platform_id);
        emit_line(out, line);
    }
    B04HeapSelfTest synthetic = b04_heap_selftest();
    B04VersionSelfTest version_synthetic = b04_version_selftest();
    B04LockSelfTest lock_synthetic = b04_lock_selftest();
    /* PLANB-55 M1: the 44.1 kHz -> 48 kHz four-refill continuity proof runs
     * before the audio thread exists, so its verdict is in every log. */
    (void)b04_audio_mix_selftest();
    b04_p2_milestone("selftests_done");
    /* Real libnx audio output: the audout thread pulls the guest mix at the
     * console's native rate (48000 Hz stereo s16). */
    b04_sw_input_start();
    b04_sw_audio_start();
    if (!sw_pres_started) b04_sw_present_start();
    b04_sw_sched_start();
    b04_t08_init();
#ifdef __SWITCH__
    b04_t39_boot_slice();
#endif
    b04_sw_mon_start();
    b04_sw_stage("audio_mon_started");
#ifdef __SWITCH__
    {
        char smap[512];
        int sn = b04_thread_stack_format(smap, sizeof(smap));
        if (sn > 0) {
            fprintf(stderr, "%s\n", smap);
            fflush(stderr);
        }
    }
#endif
    b04_p2_milestone("probe_run");
    B04RunResult *got = b04_probe_run(b04_entry, ranges, range_count,
                                      B04_STACK_TOP, B04_INITIAL_EBP);
    b04_sw_stage("guest_returned");
    b04_p2_milestone("guest_returned");
    b04_m16_shutdown();
    b04_m16_report("exit");
    b04_natimg_report("exit");
    b04_t28_async_shutdown();
    b04_t28_async_report();
    {
        extern void b04_t29_prefetch_shutdown(void);
        extern void b04_t29_prefetch_report(void);
        b04_t29_prefetch_shutdown();
        b04_t29_prefetch_report();
    }
    b04_t08_report();
    b04_t04_report("exit");
    if (b04_t39_real_mode != 0) b04_t39_real_finish();
    b04_npa_cache_report();
    got->synthetic = synthetic;
    got->version_synthetic = version_synthetic;
    got->lock_synthetic = lock_synthetic;
    got->storage_synthetic = b04_storage_selftest();
    /* Same shim the Win64 host verifies, executed on ARM64 so the no-DirectShow
     * movie path is proven on both targets.  Runs after b04_probe_run so the
     * guest auxiliary arena is mapped. */
    (void)b04_movie_shim_selftest();

    cookie_after_lo = load_dword(B04_COOKIE_VA);
    cookie_after_hi = load_dword(B04_COOKIE_VA + 4u);
    if (got->guest_ret_count > 0) {
        saved_caller_ebp = got->guest_rets[0].ebp_after;
    }

    B04ReportContext ctx = {
        .platform = "switch-arm64",
        .host = "Ryujinx ARM64/libnx, real libnx platform services and allocator",
        .stack_top = B04_STACK_TOP,
        .initial_cookie_lo = initial_cookie_lo,
        .initial_cookie_hi = initial_cookie_hi,
        .cookie_before_lo = cookie_before_lo,
        .cookie_before_hi = cookie_before_hi,
        .cookie_after_lo = cookie_after_lo,
        .cookie_after_hi = cookie_after_hi,
        .saved_caller_ebp = saved_caller_ebp,
        .startupinfo_field_cb = 0x44u,
        .cross_check_is_same_clock = 1,
    };
    int pass = b04_report(got, &ctx, emit_line, out);
    {
        static const char done[] = "MURAMASA_B04_POSTINIT_DONE";
        svcOutputDebugString(done, sizeof(done) - 1u);
        printf("%s\n", done);
    }

    {
        const char *marker = pass ? B04_TERMINAL_MARKER "\n"
                                  : "MURAMASA_B04_POSTINIT_FAILED\n";
        svcOutputDebugString(marker, strlen(marker));
        if (out) fflush(out);
        if (out && fclose(out)) {
            pass = 0;
        }
#ifdef B04_GPU
        b04_t11_report();
#endif
        b04_d2v3_report();
        b04_t07_report();
        b04_sw_audio_shutdown();
        b04_sw_input_shutdown();
        b04_sw_mon_stop();
        b04_sw_present_stop();
#ifdef B04_GPU
        /* The monitor and presenter are joined. Main is now sole consumer. */
        b04_s11_m9_finish();
#endif
        b04_ring_finish();
        if (t08_event_present || t08_audit) {
            t08_flush_samples();
            if (t08_audit && !t14_prefix_done) t14_latency_report();
            t08_drain();
            char stats[128];
            uint32_t drops=0,overw=0;
            b04_host_stage_delivery(&drops,&overw);
            snprintf(stats,sizeof(stats),"%s submitted=%u lost=%u drops=%u overw=%u",
                     t14_gpu_output?"T14_GPU_END":"T08_END",t08_total,t08_lost,drops,overw);
            if (t08_audit && !t14_prefix_done) b04_sw_evidence(stats);
        }
#ifdef B04_GPU
        b04_gpu_exit();
#endif
        if (g_sw_fb_ready) {
            framebufferClose(&g_sw_fb);
            g_sw_fb_ready = 0;
        }
        b04_stbfont_shutdown();   /* releases pl:u if the shared font was used */
        /* Stop the collector last: its writer needs the final scene/audio rows,
         * and every other host thread is already unregistered and closed. */
        m15_shutdown();
        timeExit();
        printf("%s", marker);
    }
    return pass ? 0 : 1;
}
