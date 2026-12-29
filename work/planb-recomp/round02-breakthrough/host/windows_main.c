/*
 * B04 postheap Windows x64 runtime harness.
 *
 * Runs the actual PE entry, the whole CRT cookie initializer, the original
 * caller continuation and startup block through GetStartupInfoA,
 * GetProcessHeap, the first real 0x94-byte HeapAlloc, the original
 * OSVERSIONINFOA size write and GetVersionExA.  GetProcessHeap returns a
 * stable opaque 32-bit guest token; HeapAlloc returns a separate checked
 * 32-bit guest pointer backed by the real Windows process heap.
 */
#include "b04_probe.h"
#include "t14_capture.h"
#include "b04_layout.h"
#include "b04_report.h"
#include "b04_build_id.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <mmsystem.h>

/* --- Win64 real audio output: waveOut fed by the shared guest mixer --- */
#define B04_AUDIO_FRAMES 2048
#define B04_AUDIO_BUFFERS 3
#define B04_AUDIO_RATE 44100

static HANDLE g_audio_thread = NULL;
static volatile LONG g_audio_stop = 0;
static HANDLE g_audio_event = NULL;

static DWORD WINAPI b04_audio_thread_proc(LPVOID param)
{
    (void)param;
    b04_p2_host_thread();
    static int16_t pcm[B04_AUDIO_BUFFERS][B04_AUDIO_FRAMES * 2];
    WAVEHDR hdr[B04_AUDIO_BUFFERS];
    HWAVEOUT out = NULL;
    WAVEFORMATEX fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = B04_AUDIO_RATE;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4;
    fmt.nAvgBytesPerSec = B04_AUDIO_RATE * 4;
    g_audio_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (g_audio_event == NULL) return 0;
    MMRESULT rc = waveOutOpen(&out, WAVE_MAPPER, &fmt,
                              (DWORD_PTR)g_audio_event, 0, CALLBACK_EVENT);
    if (rc != MMSYSERR_NOERROR) {
        fprintf(stderr, "AUDIO_OUT waveOutOpen failed rc=%u\n", (unsigned)rc);
        CloseHandle(g_audio_event);
        g_audio_event = NULL;
        return 0;
    }
    memset(hdr, 0, sizeof(hdr));
    int queued = 0;
    for (int i = 0; i < B04_AUDIO_BUFFERS; ++i) {
        b04_audio_mix_stereo_s16(pcm[i], B04_AUDIO_FRAMES, B04_AUDIO_RATE);
        hdr[i].lpData = (LPSTR)pcm[i];
        hdr[i].dwBufferLength = B04_AUDIO_FRAMES * 4;
        if (waveOutPrepareHeader(out, &hdr[i], sizeof(WAVEHDR)) != MMSYSERR_NOERROR) continue;
        if (waveOutWrite(out, &hdr[i], sizeof(WAVEHDR)) == MMSYSERR_NOERROR) ++queued;
    }
    fprintf(stderr, "AUDIO_OUT waveOut started rate=%u frames=%u buffers=%d\n",
            (unsigned)B04_AUDIO_RATE, (unsigned)B04_AUDIO_FRAMES, queued);
    while (InterlockedCompareExchange(&g_audio_stop, 0, 0) == 0) {
        DWORD w = WaitForSingleObject(g_audio_event, 20);
        if (w == WAIT_TIMEOUT) continue;
        for (int i = 0; i < B04_AUDIO_BUFFERS; ++i) {
            if ((hdr[i].dwFlags & WHDR_DONE) == 0) continue;
            if (InterlockedCompareExchange(&g_audio_stop, 0, 0) != 0) break;
            b04_audio_mix_stereo_s16(pcm[i], B04_AUDIO_FRAMES, B04_AUDIO_RATE);
            hdr[i].dwFlags &= ~WHDR_DONE;
            waveOutWrite(out, &hdr[i], sizeof(WAVEHDR));
        }
    }
    waveOutReset(out);
    for (int i = 0; i < B04_AUDIO_BUFFERS; ++i) {
        waveOutUnprepareHeader(out, &hdr[i], sizeof(WAVEHDR));
    }
    waveOutClose(out);
    CloseHandle(g_audio_event);
    g_audio_event = NULL;
    fprintf(stderr, "AUDIO_OUT waveOut closed\n");
    return 0;
}

static void b04_audio_start(void)
{
    if (g_audio_thread != NULL) return;
    InterlockedExchange(&g_audio_stop, 0);
    g_audio_thread = CreateThread(NULL, 0, b04_audio_thread_proc, NULL, 0, NULL);
}

static void b04_audio_shutdown(void)
{
    if (g_audio_thread == NULL) return;
    InterlockedExchange(&g_audio_stop, 1);
    if (g_audio_event != NULL) SetEvent(g_audio_event);
    WaitForSingleObject(g_audio_thread, 3000);
    CloseHandle(g_audio_thread);
    g_audio_thread = NULL;
}

static uint8_t guest_image[B04_IMAGE_SIZE];
static uint8_t guest_stack[B04_STACK_SIZE];
static uint8_t guest_teb[B04_TEB_SIZE];
static uint8_t guest_aux[B04_AUX_SIZE];

static LONG WINAPI b04_unhandled_exception(EXCEPTION_POINTERS *ep)
{
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_INT_DIVIDE_BY_ZERO) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
    uintptr_t rip = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    char buf[512];
    int n = snprintf(buf, sizeof(buf),
            "HOST_CRASH code=0x%08lx rva=0x%llx access=%llu addr=0x%llx guest_pc=0x%08x esp=0x%08x ebp=0x%08x eax=0x%08x ecx=0x%08x edx=0x%08x esi=0x%08x edi=0x%08x\n",
            code,
            (unsigned long long)(rip - base),
            (unsigned long long)ep->ExceptionRecord->ExceptionInformation[0],
            (unsigned long long)ep->ExceptionRecord->ExceptionInformation[1],
            g_insn_pc, g_esp, g_ebp, g_eax, g_ecx, g_edx, g_esi, g_edi);
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), buf, (DWORD)n, &written, NULL);
    return EXCEPTION_CONTINUE_SEARCH;
}

static void emit_stdout(void *ctx, const char *line)
{
    (void)ctx;
    fputs(line, stdout);
}

/* --- Win64 Live Display Window (StretchDIBits, enabled when B04_WINDOW=1) --- */
static CRITICAL_SECTION g_win_fb_cs;
static int g_win_fb_cs_init = 0;
static uint8_t *g_win_fb_buf = NULL;
static uint32_t g_win_fb_w = 0u;
static uint32_t g_win_fb_h = 0u;
static volatile HWND g_win_hwnd = NULL;
static int g_win_started = 0;

static LRESULT CALLBACK b04_win_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP ||
        msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) {
        /* Client pixels -> guest back buffer pixels (the guest draws
         * 1024x576 and the window stretches it). */
        int32_t gx = (int32_t)(short)LOWORD(lp);
        int32_t gy = (int32_t)(short)HIWORD(lp);
        RECT rc;
        if (GetClientRect(hwnd, &rc)) {
            int32_t cw = rc.right - rc.left;
            int32_t ch = rc.bottom - rc.top;
            uint32_t gw = g_win_fb_w ? g_win_fb_w : 1024u;
            uint32_t gh = g_win_fb_h ? g_win_fb_h : 576u;
            if (cw > 0 && ch > 0) {
                gx = (int32_t)(((int64_t)gx * (int32_t)gw) / cw);
                gy = (int32_t)(((int64_t)gy * (int32_t)gh) / ch);
            }
        }
        if (msg == WM_MOUSEMOVE) {
            b04_input_set_cursor(gx, gy);
        } else if (msg == WM_LBUTTONDOWN) {
            b04_input_mouse_button(0, 1, gx, gy);
        } else if (msg == WM_LBUTTONUP) {
            b04_input_mouse_button(0, 0, gx, gy);
        } else if (msg == WM_RBUTTONDOWN) {
            b04_input_mouse_button(1, 1, gx, gy);
        } else {
            b04_input_mouse_button(1, 0, gx, gy);
        }
        return 0;
    }
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        b04_input_key((uint32_t)wp, 1);
        return 0;
    }
    if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
        b04_input_key((uint32_t)wp, 0);
        return 0;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (g_win_fb_cs_init) {
            EnterCriticalSection(&g_win_fb_cs);
            if (g_win_fb_buf && g_win_fb_w > 0u && g_win_fb_h > 0u) {
                RECT rc;
                GetClientRect(hwnd, &rc);
                BITMAPINFO bmi;
                memset(&bmi, 0, sizeof(bmi));
                bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bmi.bmiHeader.biWidth = (LONG)g_win_fb_w;
                bmi.bmiHeader.biHeight = -(LONG)g_win_fb_h; /* top-down 32-bit BGRA */
                bmi.bmiHeader.biPlanes = 1;
                bmi.bmiHeader.biBitCount = 32;
                bmi.bmiHeader.biCompression = BI_RGB;
                SetStretchBltMode(hdc, COLORONCOLOR);
                StretchDIBits(hdc, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                              0, 0, (int)g_win_fb_w, (int)g_win_fb_h,
                              g_win_fb_buf, &bmi, DIB_RGB_COLORS, SRCCOPY);
            }
            LeaveCriticalSection(&g_win_fb_cs);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) {
        return 1;
    }
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) {
        g_win_hwnd = NULL;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static DWORD WINAPI b04_win_ui_thread(LPVOID param)
{
    uint32_t dims = (uint32_t)(uintptr_t)param;
    int w = (int)(dims >> 16);
    int h = (int)(dims & 0xFFFFu);
    if (w < 320) w = 1024;
    if (h < 240) h = 576;

    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = b04_win_wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "MuramasaPlanBWindow";
    RegisterClassA(&wc);

    RECT rc = { 0, 0, w, h };
    DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    AdjustWindowRect(&rc, style, FALSE);
    HWND hwnd = CreateWindowExA(0, wc.lpszClassName,
                                "Full Metal Daemon: Muramasa [Plan B Static Recomp]",
                                style, CW_USEDEFAULT, CW_USEDEFAULT,
                                rc.right - rc.left, rc.bottom - rc.top,
                                NULL, NULL, wc.hInstance, NULL);
    g_win_hwnd = hwnd;
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return 0;
}

void b04_host_stage_delivery(uint32_t *drops, uint32_t *overw)
{
    /* PLANB-56 M12: the Win64 host has no staging ring and no separate
     * presenter.  b04_host_present_frame() runs on the guest thread and the
     * GDI blit is synchronous, so a frame can neither lose a slot nor be
     * superseded while it waits.  The two counters stay 0 on purpose: writing
     * an invented number here would make the two hosts look comparable when
     * their delivery models are not. */
    if (drops) *drops = 0u;
    if (overw) *overw = 0u;
}

#ifdef B04_T14_BGRA
#include "t14_full_frame.inc"
#endif
void b04_host_present_frame_va(uint32_t pix_va, const uint8_t *bgra, uint32_t width,
                               uint32_t height, uint32_t pitch, uint32_t frame_index)
{
    (void)pix_va;
    b04_host_present_frame(bgra, width, height, pitch, frame_index);
}
void b04_host_present_frame(const uint8_t *bgra, uint32_t width, uint32_t height,
                            uint32_t pitch, uint32_t frame_index)
{
    static int enabled = -1;
#ifdef B04_T14_BGRA
    if (t14_digests.asked) {
        AcquireSRWLockExclusive(&t14_digests.lock);
        t14_digest_record(bgra,width,height,pitch,frame_index);
    }
#endif
    if (t14_cached.enabled) {
        if (!bgra || !frame_index || width!=1024u || height!=576u || pitch<width*4u)
            InterlockedIncrement((volatile LONG*)&t14_cached.invalid_canvases);
        else
            InterlockedIncrement((volatile LONG*)&t14_cached.canvases);
    }
#ifdef B04_T14_BGRA
    if (t14_digests.asked) ReleaseSRWLockExclusive(&t14_digests.lock);
#endif
    if (b04_t18_ref_on) {
        b04_t18_ref_present(bgra, width, height, pitch, frame_index);
    }
    if (enabled < 0) {
        const char *v = getenv("B04_WINDOW");
        enabled = (v && v[0] == '1') ? 1 : 0;
    }
    if (!enabled || !bgra || width == 0u || height == 0u) return;

    if (!g_win_fb_cs_init) {
        InitializeCriticalSection(&g_win_fb_cs);
        g_win_fb_cs_init = 1;
    }
    EnterCriticalSection(&g_win_fb_cs);
    size_t need = (size_t)width * (size_t)height * 4u;
    if (g_win_fb_w != width || g_win_fb_h != height || !g_win_fb_buf) {
        uint8_t *nb = (uint8_t *)realloc(g_win_fb_buf, need);
        if (nb) {
            g_win_fb_buf = nb;
            g_win_fb_w = width;
            g_win_fb_h = height;
        }
    }
    if (g_win_fb_buf && g_win_fb_w == width && g_win_fb_h == height) {
        if (pitch == width * 4u) {
            memcpy(g_win_fb_buf, bgra, need);
        } else {
            for (uint32_t y = 0u; y < height; ++y) {
                memcpy(g_win_fb_buf + (size_t)y * (size_t)width * 4u,
                       bgra + (size_t)y * (size_t)pitch, (size_t)width * 4u);
            }
        }
    }
    LeaveCriticalSection(&g_win_fb_cs);

    if (!g_win_started) {
        g_win_started = 1;
        uint32_t packed = ((width & 0xFFFFu) << 16) | (height & 0xFFFFu);
        HANDLE th = CreateThread(NULL, 0, b04_win_ui_thread, (LPVOID)(uintptr_t)packed, 0, NULL);
        if (th) CloseHandle(th);
    }
    HWND hwnd = g_win_hwnd;
    if (hwnd) {
        InvalidateRect(hwnd, NULL, FALSE);
    }
}

static uint32_t load_dword(uint32_t va)
{
    uint32_t value;
    memcpy(&value, guest_image + (va - B04_IMAGE_BASE), 4);
    return value;
}

typedef struct {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
} B04_RTL_OSVERSIONINFOW;
typedef LONG (WINAPI *B04_RtlGetVersionFn)(B04_RTL_OSVERSIONINFOW *);

static void emit_native_version_reference(void)
{
    OSVERSIONINFOA api;
    B04_RTL_OSVERSIONINFOW physical;
    B04_RtlGetVersionFn rtl = NULL;
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (ntdll != NULL) {
        rtl = (B04_RtlGetVersionFn)(void *)GetProcAddress(ntdll, "RtlGetVersion");
    }
    memset(&api, 0, sizeof(api));
    api.dwOSVersionInfoSize = sizeof(api);
    BOOL api_ok = GetVersionExA(&api);
    memset(&physical, 0, sizeof(physical));
    physical.dwOSVersionInfoSize = sizeof(physical);
    LONG physical_ok = rtl ? rtl(&physical) : -1;
    printf("{\"platform\":\"windows-x64\",\"event\":\"version_reference\","
           "\"identity\":\"api and physical kept distinct\","
           "\"native_getversionexa\":{\"ok\":%s,\"size\":%u,"
           "\"major\":%u,\"minor\":%u,\"build\":%u,\"platform\":%u,"
           "\"csd_first\":%u},"
           "\"physical_rtlgetversion\":{\"ok\":%s,\"ntstatus\":\"0x%08" PRIx32 "\","
           "\"major\":%u,\"minor\":%u,\"build\":%u,\"platform\":%u},"
           "\"guest_profile\":{\"name\":\"%s\","
           "\"major\":%u,\"minor\":%u,\"build\":%u,\"platform\":%u}}\n",
           api_ok ? "true" : "false", api.dwOSVersionInfoSize,
           api.dwMajorVersion, api.dwMinorVersion, api.dwBuildNumber,
           api.dwPlatformId, (unsigned)api.szCSDVersion[0],
           physical_ok == 0 ? "true" : "false", (uint32_t)physical_ok,
           physical.dwMajorVersion, physical.dwMinorVersion,
           physical.dwBuildNumber, physical.dwPlatformId,
           b04_guest_windows_profile()->name,
           b04_guest_windows_profile()->major,
           b04_guest_windows_profile()->minor,
           b04_guest_windows_profile()->build,
           b04_guest_windows_profile()->platform_id);
}

void b04_start_watchdog(void);
int main(void)
{
    const char *msg_selftest = getenv("B04_MESSAGE_SELFTEST");
    b04_p2_boot_entry(B04_BUILD_ID);
    if (msg_selftest != NULL) {
        /* PLANB-52 Step 3: `B04_MESSAGE_SELFTEST=timer` runs only the
         * guest-memory-free SetTimer/KillTimer/WM_TIMER proof (the full
         * message fixture needs the boot ranges installed). */
        if (msg_selftest[0] == 't' || msg_selftest[0] == 'T') {
            return b04_wm_timer_selftest() ? 0 : 1;
        }
        return b04_message_selftest() ? 0 : 1;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    static B04Range ranges[16 + B04_MAX_PLATFORM_CALLS];
    size_t range_count = 0;
    uint32_t initial_cookie_lo, initial_cookie_hi;
    uint32_t cookie_before_lo, cookie_before_hi;
    uint32_t cookie_after_lo, cookie_after_hi;
    uint32_t saved_caller_ebp = 0;

    memset(guest_image, 0, sizeof(guest_image));
    memset(guest_stack, 0, sizeof(guest_stack));
    memset(guest_teb, 0, sizeof(guest_teb));
    memset(guest_aux, 0, sizeof(guest_aux));
    b04_load_image(guest_image);
    memcpy(guest_teb, &(uint32_t){B04_INITIAL_FS0}, 4);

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

    printf("{\"platform\":\"windows-x64\",\"run_id\":\"B04-initptd-01\","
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

    AddVectoredExceptionHandler(1, b04_unhandled_exception);
    b04_start_watchdog();
    {
        const char *win = getenv("B04_WINDOW");
        const char *aud = getenv("B04_AUDIO");
        if ((win != NULL && win[0] == '1') || (aud != NULL && aud[0] == '1')) {
            b04_audio_start();
        }
    }
    emit_native_version_reference();
    fprintf(stderr, "stage heap_selftest\n"); fflush(stderr);
    B04HeapSelfTest synthetic = b04_heap_selftest();
    fprintf(stderr, "stage version_selftest\n"); fflush(stderr);
    B04VersionSelfTest version_synthetic = b04_version_selftest();
    fprintf(stderr, "stage lock_selftest\n"); fflush(stderr);
    B04LockSelfTest lock_synthetic = b04_lock_selftest();
    (void)b04_audio_mix_selftest();
    b04_p2_milestone("selftests_done");
    fprintf(stderr, "stage probe_run\n"); fflush(stderr);
    const char *cache_test=getenv("B04_T14_CACHED");
    t14_cached.enabled=b04_bounded_host_smoke(NULL,NULL) && cache_test && !strcmp(cache_test,"1");
#ifdef B04_T14_BGRA
    t14_digest_begin();
#endif
    b04_p2_milestone("probe_run");
    B04RunResult *got = b04_probe_run(b04_entry, ranges, range_count,
                                      B04_STACK_TOP, B04_INITIAL_EBP);
    b04_p2_milestone("guest_returned");
    b04_m16_shutdown();
    b04_m16_report("exit");
    b04_natimg_report("exit");
    b04_t08_report();
    if (b04_t18_ref_on) b04_t18_ref_finish();
    if (b04_t39_real_mode != 0) b04_t39_real_finish();
    b04_sync_cv_report("exit");
    if (t14_cached.enabled || getenv("B04_INPUT_SELFTEST") != NULL)
        t14_cached.input_ok=b04_input_key_selftest()!=0;
    b04_t04_report("exit");
    b04_npa_cache_report();
    b04_ring_finish();
    fprintf(stderr, "stage probe_run_done\n"); fflush(stderr);
    got->synthetic = synthetic;
    got->version_synthetic = version_synthetic;
    got->lock_synthetic = lock_synthetic;
    got->storage_synthetic = b04_storage_selftest();
    /* The shim self-test plants a file name in the guest auxiliary arena, so
     * it runs after b04_probe_run installed the guest ranges. */
    (void)b04_movie_shim_selftest();

    cookie_after_lo = load_dword(B04_COOKIE_VA);
    cookie_after_hi = load_dword(B04_COOKIE_VA + 4u);
    if (got->guest_ret_count > 0) {
        saved_caller_ebp = got->guest_rets[0].ebp_after;
    }

    B04ReportContext ctx = {
        .platform = "windows-x64",
        .host = "Windows x64, real process heap and Win32 heap operations",
        .stack_top = B04_STACK_TOP,
        .initial_cookie_lo = initial_cookie_lo,
        .initial_cookie_hi = initial_cookie_hi,
        .cookie_before_lo = cookie_before_lo,
        .cookie_before_hi = cookie_before_hi,
        .cookie_after_lo = cookie_after_lo,
        .cookie_after_hi = cookie_after_hi,
        .saved_caller_ebp = saved_caller_ebp,
        .startupinfo_field_cb = 0x44u,
        .cross_check_is_same_clock = 0,
    };
    int pass = b04_report(got, &ctx, emit_stdout, NULL);
#ifdef B04_T14_BGRA
    t14_digest_end();
#endif

    if (b04_bounded_host_smoke(NULL,NULL)) {
        printf(pass ? "T14_BOUNDED_HOST_SMOKE_PASS\n" : "T14_BOUNDED_HOST_SMOKE_FAIL\n");
    } else {
        printf(pass ? B04_TERMINAL_MARKER "\n"
                    : "MURAMASA_B04_POSTINIT_FAILED\n");
    }
    b04_d2v3_report();
    b04_t07_report();
    b04_audio_shutdown();
    return pass ? 0 : 1;
}
