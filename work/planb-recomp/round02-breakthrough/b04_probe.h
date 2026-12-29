#ifndef B04_PROBE_H
#define B04_PROBE_H

#include <stddef.h>
#include <stdint.h>
#include <setjmp.h>
#include "host/t27_api.h"

/*
 * B04 heap-bootstrap probe ABI.
 *
 * The generated original-x86 C is written against the generic recomp macros.
 * B04_GUEST_RET performs a real x86 RET pop.  The host import ABI performs
 * real platform calls, applies guest stdcall cleanup, and returns into the
 * generated continuation.  Heap handles are opaque typed 32-bit guest tokens;
 * guest allocation pointers are separate checked mappings backed by the real
 * Windows process heap (or the Switch host's actual allocator).
 */

#ifdef __SWITCH__
/* libnx main-thread stack is smaller than the Windows host stack.  The
 * platform-call log is a bounded record of the *first* N calls (later calls
 * only bump platform_call_total), so the console can keep a much smaller
 * window: 65536 x ~1.3 KB was 89 MB of .bss for a report nobody reads on the
 * console.  16384 entries still cover the whole boot, and the console's .bss
 * drops by ~67 MB. */
#define B04_MAX_PLATFORM_CALLS 16384
#define B04_MAX_MEMORY_ACCESSES 2048
#define B04_MAX_WATCH_READS 64
#define B04_MAX_GUEST_RETS 4096
#define B04_MAX_PC_NOTES 1024
#define B04_MAX_STACK_TRACES 32
#else
#define B04_MAX_PLATFORM_CALLS 65536
#define B04_MAX_MEMORY_ACCESSES 4096
#define B04_MAX_WATCH_READS 64
#define B04_MAX_GUEST_RETS 4096
#define B04_MAX_PC_NOTES 2048
#define B04_MAX_STACK_TRACES 64
#endif
#define B04_MAX_DISPATCH_STEPS 16
#define B04_MAX_HEAP_HANDLES 16384
#define B04_MAX_HEAP_ALLOCS 16384
#define B04_MAX_MODULES 8
#define B04_MAX_THUNKS 64
#define B04_HEAP_TOKEN_BASE 0x4D480000u
#define B04_GUEST_HEAP_ALIGN 16u

typedef struct {
    uint32_t base;
    uint8_t *data;
    size_t size;
    int writable;
    const char *name;
} B04Range;

/* --- PLANB-48 guest-memory fast path ------------------------------------
 *
 * The lifted guest executes 5+ guest loads per basic block, so the resolver
 * is the hottest function in the whole port.  A live guest heap allocation
 * is resolved with one page-table load plus the original bounds check, and
 * everything else (image/static ranges, heap pages shared by two
 * allocations, invalid addresses, the memory-access report and the watch
 * points) falls back to b04_mem_slow(), which is the pre-PLANB-48 path with
 * exactly the same semantics.  No fast-path branch here changes what the
 * guest may read or write.
 */
typedef struct {
    int used;
    int active;
    uint32_t token;
    uint32_t guest_va;
    uint32_t guest_size;
    uint32_t requested_size;
    uint32_t flags;
    uint64_t native_value;
    void *native_ptr;
    int zeroed;
    uint32_t t15_gen;
    uint8_t t15_immutable_img;
} GuestHeapAlloc;

#define B04_HEAP_PAGE_SHIFT 12u
#define B04_HEAP_PAGE_SLOW 0xFFFFu
extern GuestHeapAlloc heap_allocs[];
extern uint16_t b04_heap_page_owner[];   /* [b04_fast_heap_pages] */
extern uint16_t b04_heap_page_owner2[];  /* second owner of a shared page */
extern uint32_t b04_fast_heap_base;
extern uint32_t b04_fast_heap_pages;
/* Non-zero while a per-access side effect (memory-access record, watch
 * point, caller-read counter) still needs the slow tail.  It is a plain
 * global so the hot path does not pay a thread-local lookup for it. */
extern int b04_mem_bookkeeping;
uint8_t *b04_mem_slow(uint32_t address, size_t width);
extern int b04_verify_mem;
void b04_mem_verify(uint32_t address, size_t width, GuestHeapAlloc *fast);
uint8_t *b04_mem_heap_tail(uint32_t address, size_t width, GuestHeapAlloc *a);

/* --- PLANB-49 inline resolver -------------------------------------------
 *
 * A lifted basic block resolves several guest memory operands, and every one
 * of them used to pay one out-of-line call plus -- for anything that was not
 * a single-owner heap page -- the whole b04_mem_slow() with its thread-local
 * range cache.  The two windows that cover almost every access are now
 * resolved in one width-specialised leaf (b04_mem8/16/32/64_ptr):
 *
 *   1. the O(1) guest-heap page index (the PLANB-48 fast path, minus the
 *      second-owner branch, which moved to the cold helper) -- checked first
 *      because the PLANB-49 profile shows guest-heap operands outnumber PE
 *      image operands roughly 4:1, so the dominant class keeps the cost it
 *      had in PLANB-48;
 *   2. the contiguous PE image window  [B04_IMAGE_BASE, +B04_IMAGE_SIZE),
 *      which is exactly the span pe_header/pe_text/pe_rdata/pe_data_bss
 *      cover with no gaps, all backed by the one guest_image buffer -- this
 *      is what used to take the full b04_mem_slow() range walk.
 *
 * Everything else -- the guest stack, the TEB, the auxiliary arena, heap
 * pages shared by two allocations, unmapped addresses, the memory-access
 * report, the watch points and the invalid-memory diagnosis -- keeps the
 * byte-identical pre-PLANB-49 body in b04_mem_ptr_cold().
 *
 * b04_mem_bookkeeping is the same gate the PLANB-48 heap fast path already
 * used: it is 1 while the memory-access report is still filling or while a
 * heap watch window is armed.  In that state the access takes the cold path
 * and records exactly what it used to record; with the flag at 0 the old
 * path recorded nothing for an address inside either window either, so the
 * inline return observes no behavioural change.  (The one non-heap watch the
 * port arms -- the CRT FILETIME window -- is a guest *stack* address, so it
 * can never match an image or heap operand; stack operands always keep the
 * b04_mem_slow() path for exactly that reason.)
 */
extern const uint8_t *b04_fast_image_data;
extern uint32_t b04_fast_image_base;
extern uint32_t b04_fast_image_window;

#ifndef B04_ALWAYS_INLINE
#if defined(_MSC_VER)
#define B04_ALWAYS_INLINE __forceinline
#define B04_NOINLINE __declspec(noinline)
#elif defined(__GNUC__)
#define B04_ALWAYS_INLINE inline __attribute__((always_inline))
#define B04_NOINLINE __attribute__((noinline))
#else
#define B04_ALWAYS_INLINE inline
#define B04_NOINLINE
#endif
#endif
#ifndef likely
#if defined(__GNUC__) && !defined(_MSC_VER)
#define likely(x)   __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#else
#define likely(x)   (x)
#define unlikely(x) (x)
#endif
#endif

B04_NOINLINE uint8_t *b04_mem_ptr_cold(uint32_t address, size_t width);

#ifdef B04_T14_ACCESS
enum { T14_DIRECT=1, T14_SPAN=2, T14_KNOWN=4, T14_PUBLISH=8, T14_BLIT=16,
       T14_ESCAPE=32, T14_FOREIGN=64, T14_CALLBACK=128, T14_RANGE=256, T14_FREE=512,T14_EXIT_CALL=1024 };
void b04_t14_touch(uint32_t va,size_t n,const void *host,uint32_t via);
#define T14_TOUCH(va,n,host,via) b04_t14_touch((va),(n),(host),(via))
static B04_ALWAYS_INLINE uint8_t *b04_mem_ptr_inside(uint32_t address, size_t width)
#else
#define T14_TOUCH(va,n,host,via) ((void)0)
static B04_ALWAYS_INLINE uint8_t *b04_mem_ptr(uint32_t address, size_t width)
#endif
{
    uint32_t off = address - b04_fast_heap_base;
    if (likely(off < (b04_fast_heap_pages << B04_HEAP_PAGE_SHIFT))) {
        uint16_t idx = b04_heap_page_owner[off >> B04_HEAP_PAGE_SHIFT];
        if (likely(idx != 0u && idx != B04_HEAP_PAGE_SLOW)) {
            GuestHeapAlloc *a = &heap_allocs[idx - 1u];
            /* `address >= a->guest_va` is implied by the wrap-safe span
             * check once width <= guest_size holds. */
            if (likely(a->active && width <= a->guest_size &&
                       address - a->guest_va <= a->guest_size - (uint32_t)width)) {
                if (unlikely(b04_mem_bookkeeping)) {
                    return b04_mem_heap_tail(address, width, a);
                }
                return (uint8_t *)a->native_ptr + (address - a->guest_va);
            }
        }
    }
    off = address - b04_fast_image_base;
    if (likely(off < b04_fast_image_window) &&
        likely(width <= b04_fast_image_window - off) &&
        likely(!b04_mem_bookkeeping)) {
        return (uint8_t *)b04_fast_image_data + off;
    }
    return b04_mem_ptr_cold(address, width);
}
#ifdef B04_T14_ACCESS
static B04_ALWAYS_INLINE uint8_t *b04_mem_ptr(uint32_t address,size_t width)
{
    uint8_t *p=b04_mem_ptr_inside(address,width);
    T14_TOUCH(address,width,p,T14_DIRECT);
    return p;
}
#endif

typedef enum {
    B04_STOP_NONE = 0,
    B04_STOP_EXTERNAL_IAT,
    B04_STOP_UNSUPPORTED_API,
    B04_STOP_UNSUPPORTED_HOST_API,
    B04_STOP_PLATFORM_ERROR,
    B04_STOP_INVALID_MEMORY,
    B04_STOP_UNTRANSLATED_BRANCH,
    B04_STOP_UNSUPPORTED_CRT,
    B04_STOP_RETURNED_WITHOUT_CONTINUATION,
    B04_STOP_COMPLETED,
    B04_STOP_MILESTONE
} B04StopStatus;

typedef struct {
    uint32_t address;
    uint32_t value;
    uint8_t width;
    const char *range;
} B04MemoryAccess;

typedef struct {
    uint32_t site;
    uint32_t iat_slot;
    const char *dll;
    const char *symbol;
    uint32_t on_disk_value;
    uint16_t arg_bytes;
    uint16_t abi_kind;
    uint32_t return_va;
} B04ImportBinding;

extern const B04ImportBinding b04_import_bindings[];
extern const unsigned b04_import_binding_count;
extern const uint32_t b04_extra_slot_vas[];
extern const unsigned b04_extra_slot_count;
extern const uint32_t b04_extra_slot_on_disk_values[];
extern const unsigned b04_extra_slot_on_disk_value_count;

typedef struct {
    uint32_t address;
    uint32_t value;
    uint8_t width;
} B04WatchRead;

typedef struct {
    unsigned seq;
    uint32_t ret_va;
    uint32_t target;
    uint32_t expected;
    uint32_t esp_before;
    uint32_t esp_after;
    uint32_t ebp_after;
    int matched;
} B04GuestRet;

typedef struct {
    unsigned seq;
    uint32_t pc;
    const char *what;
} B04PcNote;

#define B04_STACK_TRACE_SLOTS 16
typedef struct {
    unsigned seq;
    uint32_t tag_pc;
    uint32_t reg_eax, reg_ebx, reg_ecx, reg_edx, reg_esi, reg_edi;
    uint32_t reg_ebp, reg_esp, reg_seh_ebp;
    uint32_t dwords[B04_STACK_TRACE_SLOTS];
    uint32_t valid_mask;
} B04StackTrace;

#define B04_MAX_FP_STATES 16
/* 16384 x ~0.6 KB = ~10 MB.  The old 2048-slot table was ~35 MB because every
 * record carried a 16.6 KB FindFirstFileA name table.  Moving that table out
 * of line made a much larger table cheaper, and PLANB-49 Batch C needs the
 * room: a Chapter 1 load keeps ~1900 events alive at peak, so 2048 slots plus
 * thread handles hit exactly 2048/2048 and the script sub-thread spawn failed. */
#define B04_MAX_GUEST_HANDLES 16384
#define B04_GUEST_HANDLE_BASE 0x4E000000u
typedef struct {
    unsigned seq;
    uint32_t tag_pc;
    uint16_t control_word;
    uint16_t status_word;
    uint32_t mxcsr;
    int32_t fp_top;
    int32_t fp_cmp;
    uint16_t fp_cc;
} B04FpState;

typedef struct {
    unsigned index;
    int used;
    int is_process_heap;
    uint32_t token;
    uint64_t native_handle;
    uint32_t native_lo;
    uint32_t native_hi;
    unsigned calls;
    const char *source;
} B04HeapHandleRecord;

typedef struct {
    unsigned index;
    int used;
    int active;
    uint32_t heap_token;
    uint32_t guest_va;
    uint32_t guest_size;
    uint32_t flags;
    uint64_t native_ptr;
    uint32_t native_lo;
    uint32_t native_hi;
    uint32_t requested_size;
    int zeroed;
} B04HeapAllocRecord;

typedef struct {
    unsigned index;
    int used;
    char name[64];
    uint32_t token;
    uint64_t native;
    uint32_t native_lo;
    uint32_t native_hi;
    int is_main;
    int native_ok;
    const char *source;
} B04ModuleRecord;

typedef struct {
    unsigned index;
    int used;
    uint32_t thunk_va;
    uint32_t module_token;
    char module[64];
    char symbol[64];
    uint16_t arg_bytes;
    uint16_t abi_kind;
    uint64_t native;
    uint32_t native_lo;
    uint32_t native_hi;
    int native_resolved;
    int implemented;
    const char *source;
} B04ProcRecord;

typedef struct {
    unsigned checks;
    unsigned failed;
    char first_failure[160];
    int zero_fill_ok;
    int alignment_ok;
    int repeat_token_ok;
    int invalid_handle_ok;
    int stale_handle_ok;
    int oversized_ok;
    int bounds_ok;
    uint32_t token;
    uint32_t zero_ptr;
    uint32_t zero_size;
    uint32_t invalid_token;
    uint32_t stale_token;
    uint32_t oversize_size;
    uint32_t bounds_ptr;
} B04HeapSelfTest;

typedef struct {
    uint32_t site;
    uint32_t iat_slot;
    uint32_t target_raw;
    uint32_t on_disk_value;
    uint32_t return_address;
    uint32_t saved_esp;
    uint32_t esp_at_call;
    uint32_t esp_after;
    uint32_t eax_before;
    uint32_t eax_after;
    const char *dll;
    const char *symbol;
    const char *source;
    uint16_t abi_kind;
    uint16_t supported;
    uint32_t arg0_va;
    uint32_t arg0_range_offset;
    const char *arg0_range;
    uint32_t out_before_lo;
    uint32_t out_before_hi;
    uint32_t out_after_lo;
    uint32_t out_after_hi;
    uint64_t returned_filetime;
    uint64_t source_raw;
    uint64_t host_check_filetime;
    uint32_t written_lo;
    uint32_t written_hi;
    uint32_t aux0;
    uint32_t aux1;
    /* GetStartupInfoA 32-bit guest marshalling (STARTUPINFOA, 0x44 bytes). */
    uint32_t startupinfo_va;
    uint32_t startupinfo_cb;
    uint32_t startupinfo_flags;
    uint32_t startupinfo_show;
    uint32_t startupinfo_handles[3];
    uint64_t startupinfo_host_handles[3];
    uint32_t startupinfo_bytes;
    uint32_t startupinfo_caller_reads;
    /* GetProcessHeap / HeapAlloc / HeapFree. */
    uint64_t handle64;
    uint32_t handle_low;
    uint32_t handle_high;
    int handle_representable;
    uint32_t heap_token_in;
    uint32_t heap_flags;
    uint32_t heap_size;
    uint32_t heap_token_out;
    uint32_t guest_ptr;
    uint32_t guest_alloc_size;
    uint32_t heap_handle_index;
    uint32_t heap_alloc_index;
    uint64_t native_ptr;
    uint32_t native_ptr_lo;
    uint32_t native_ptr_hi;
    uint32_t native_handle_lo;
    uint32_t native_handle_hi;
    int token_stable;
    uint32_t token_previous;
    int alloc_ok;
    int zeroed;
    int invalid_handle;
    int invalid_flags;
    int free_ok;
    uint32_t free_token;
    uint32_t free_guest_ptr;
    /* GetVersionExA. */
    uint32_t versioninfo_va;
    uint32_t versioninfo_size;
    uint32_t versioninfo_major;
    uint32_t versioninfo_minor;
    uint32_t versioninfo_build;
    uint32_t versioninfo_platform;
    uint32_t versioninfo_csd;
    /* GetVersionExA x86 OSVERSIONINFOA request and guest compatibility profile. */
    uint32_t versioninfo_requested;
    uint32_t versioninfo_output;
    uint32_t version_profile_major;
    uint32_t version_profile_minor;
    uint32_t version_profile_build;
    uint32_t version_profile_platform;
    const char *version_profile_name;
    const char *version_profile_source;
    int version_profile_used;
    int version_profile_match;
    int version_invalid_size;
    int version_writable;
    /* HeapCreate / HeapDestroy and GetModuleHandleA. */
    uint32_t heap_initial_size;
    uint32_t heap_max_size;
    char module_name[64];
    /* Guest Win32 module / procedure namespace. */
    uint32_t guest_module_token;
    uint32_t guest_module_native_lo;
    uint32_t guest_module_native_hi;
    int guest_module_is_main;
    int guest_module_native_ok;
    uint32_t proc_module_token;
    char proc_symbol[64];
    uint32_t proc_thunk_va;
    uint64_t proc_native;
    uint32_t proc_native_lo;
    uint32_t proc_native_hi;
    int proc_native_resolved;
    int proc_implemented;
    int proc_not_found;
    int via_guest_thunk;
    /* FLS / TLS ordinary storage services. */
    uint32_t fls_index;
    uint32_t fls_value;
    uint32_t fls_callback;
    int fls_alloc_ok;
    int fls_set_ok;
    int fls_get_ok;
    int fls_free_ok;
    int fls_available;
    uint32_t tls_index;
    uint32_t tls_value;
    int tls_alloc_ok;
    int tls_set_ok;
    int tls_get_ok;
    int tls_free_ok;
    int target_ok;
    int return_address_ok;
    int stack_delta_ok;
    int arg0_valid;
    int semantic_ok;
    /* B04-initptd-01 general Win32 service observations. */
    uint32_t io_handle;
    uint32_t io_file_type;
    uint32_t interlocked_ptr;
    uint32_t interlocked_old;
    uint32_t interlocked_new;
    uint32_t cs_guest_va;
    uint32_t string_va;
    uint32_t string_len;
    char string_text[160];
    /* B04-postinit-repair-02 file/archive services. */
    const char *file_op;
    char file_requested[160];
    char file_resolved[260];
    uint32_t file_handle;
    uint32_t file_bytes;
    uint32_t file_offset;
    int file_approved;
} B04PlatformCall;


#define B04_MAX_RESOLVED_IAT 8
#define B04_MAX_CRITICAL_SECTIONS 64
#define B04_MAX_CRT_ALLOCS 4096
#define B04_CRT_HEAP_TOKEN 0x4D470001u

typedef struct {
    unsigned index;
    int used;
    uint32_t iat_slot;
    uint32_t on_disk_value;
    uint32_t resolved_thunk_va;
    uint64_t native;
    int native_resolved;
    int implemented;
    char symbol[64];
    char dll[64];
    const char *source;
} B04ResolvedIat;

typedef struct {
    unsigned index;
    int used;
    uint32_t guest_va;
    uint32_t spin_count;
    uint32_t owner_thread;
    uint32_t recursion;
    uint32_t max_recursion;
    uint32_t enter_count;
    uint32_t leave_count;
    int initialized;
    int ever_initialized;
    int deleted;
    int error;
    uint64_t native;
    const char *source;
} B04CriticalSectionRecord;

typedef struct {
    unsigned index;
    int used;
    int active;
    uint32_t nmemb;
    uint32_t element_size;
    uint32_t requested_size;
    uint32_t guest_va;
    uint32_t guest_size;
    uint64_t native_ptr;
    int zeroed;
    int overflow;
    const char *source;
} B04CrtAllocRecord;

typedef struct {
    unsigned checks;
    unsigned failed;
    char first_failure[160];
    int init_ok;
    int recursion_ok;
    int max_recursion_ok;
    int ownership_ok;
    int delete_ok;
    int enter_after_delete_rejected;
    int unknown_enter_rejected;
    uint32_t guest_va;
    uint32_t max_recursion;
} B04LockSelfTest;

typedef struct {
    unsigned checks;
    unsigned failed;
    char first_failure[160];
    int module_self_ok;
    int module_case_insensitive_ok;
    int module_unknown_null_ok;
    int module_main_base_ok;
    int proc_exact_ok;
    int proc_case_sensitive_ok;
    int proc_unknown_null_ok;
    int thunk_token_distinct_ok;
    int thunk_lookup_ok;
    int fls_available;
    int fls_alloc_ok;
    int fls_set_ok;
    int fls_get_ok;
    int fls_free_ok;
    int tls_alloc_ok;
    int tls_set_ok;
    int tls_get_ok;
    int tls_free_ok;
    uint32_t module_token;
    uint32_t thunk_va;
    uint32_t fls_index;
    uint32_t tls_index;
} B04StorageSelfTest;

/* Result of the portable no-COM movie shim self-test (guest function
 * 0x469190): the shim must claim the call and the caller must return 0. */
typedef struct {
    int ok;
    int consumed;
    uint32_t name_va;
    char name[64];
} B04MovieShimSelfTest;

typedef struct {
    unsigned checks;
    unsigned failed;
    char first_failure[160];
    int size_ok;
    int invalid_size_rejected;
    int no_write_on_invalid;
    int canary_ok;
    int profile_matches_expected;
    uint32_t profile_major;
    uint32_t profile_minor;
    uint32_t profile_build;
    uint32_t profile_platform;
} B04VersionSelfTest;

typedef struct {
    B04StopStatus status;
    uint32_t boundary_site;
    uint32_t stop_site;
    uint32_t stop_pc;
    uint32_t stop_target;
    uint32_t iat_slot;
    uint32_t target_raw;
    uint32_t return_address;
    uint32_t saved_esp;
    uint32_t esp_at_stop;
    const char *dll;
    const char *symbol;
    const char *stop_reason;
    uint32_t on_disk_value;
    int binding_found;
    uint32_t invalid_address;
    uint32_t platform_error_code;
    uint32_t guest_eax, guest_ebx, guest_ecx, guest_edx;
    uint32_t guest_esi, guest_edi, guest_ebp, guest_esp, guest_seh_ebp;
    uint32_t guest_return_va;
    uint32_t caller_continuation_va;
    uint32_t last_success_pc;
    uint32_t last_success_aux;
    const char *last_success_what;
    unsigned stack_accesses;
    unsigned memory_access_count;
    B04MemoryAccess memory_accesses[B04_MAX_MEMORY_ACCESSES];
    unsigned platform_call_count;
    unsigned long long platform_call_total;
    unsigned nss_file_requests;
    char last_file_requested[64];
    B04PlatformCall platform_calls[B04_MAX_PLATFORM_CALLS];
    unsigned watch_read_count;
    B04WatchRead watch_reads[B04_MAX_WATCH_READS];
    int watch_complete;
    int watch_closed_at_cookie_ret;
    uint32_t watch_start_pc;
    uint32_t watch_end_pc;
    unsigned guest_ret_count;
    B04GuestRet guest_rets[B04_MAX_GUEST_RETS];
    unsigned pc_note_count;
    B04PcNote pc_notes[B04_MAX_PC_NOTES];
    unsigned stack_trace_count;
    B04StackTrace stack_traces[B04_MAX_STACK_TRACES];
    unsigned fp_state_count;
    B04FpState fp_states[B04_MAX_FP_STATES];
    unsigned startupinfo_caller_reads;
    int startupinfo_watch_closed;
    int dispatcher_used;
    unsigned dispatcher_steps;
    int cookie_final_ret_seen;
    int seh_prolog_ret_seen;
    int startup_entered;
    int caller_continuation_entered;
    int getstartupinfoa_returned;
    int getprocessheap_returned;
    int heapalloc_returned;
    int getversionexa_returned;
    int heapfree_returned;
    int heapalloc_stop;
    int version_branch_taken;
    int version_fields_read;
    unsigned version_field_read_count;
    int heapcreate_returned;
    int heapdestroy_returned;
    int fls_init_entered;
    int getmodulehandlea_returned;
    int fls_exports_resolution_entered;
    int fls_lookup_fallback_taken;
    int fls_selected;
    int tls_fallback_selected;
    int fls_exports_resolved_count;
    int fls_exports_all_resolved;
    int tlsalloc_returned;
    int tlssetvalue_returned;
    unsigned module_count;
    B04ModuleRecord modules[B04_MAX_MODULES];
    unsigned proc_count;
    B04ProcRecord procs[B04_MAX_THUNKS];
    unsigned heap_handle_count;
    B04HeapHandleRecord heap_handles[B04_MAX_HEAP_HANDLES];
    unsigned heap_alloc_count;
    B04HeapAllocRecord heap_allocs[B04_MAX_HEAP_ALLOCS];
    /* B04-crt-locks continuation observations. */
    int crt_lock_init_callee_entered;
    int crt_lock_init_callee_returned;
    int mtinit_entered;
    int mtinit_done;
    int mtinit_lock_count;
    int fls_alloc_call_returned;
    int fls_set_call_returned;
    int initptd_stop_hit;
    uint32_t fls_index_after_alloc;
    uint32_t ptd_guest_ptr;
    unsigned resolved_iat_count;
    B04ResolvedIat resolved_iat[B04_MAX_RESOLVED_IAT];
    unsigned critical_section_count;
    B04CriticalSectionRecord critical_sections[B04_MAX_CRITICAL_SECTIONS];
    unsigned crt_alloc_count;
    B04CrtAllocRecord crt_allocs[B04_MAX_CRT_ALLOCS];
    /* B04-initptd-01: original per-thread worker-context continuation. */
    int initptd_entered;
    int initptd_returned;
    int initptd_funclet_entered;
    int ptd_thread_store_done;
    int fls_init_returned;
    unsigned worker_ctx_size;
    uint32_t worker_ctx_va;
    int worker_ctx_before_valid;
    int worker_ctx_after_init_valid;
    int worker_ctx_after_tid_valid;
    uint32_t worker_ctx_before_nonzero;
    uint32_t worker_ctx_after_init_nonzero;
    uint32_t worker_ctx_after_tid_nonzero;
    uint32_t worker_ctx_changed_init_bytes;
    uint32_t worker_ctx_changed_tid_bytes;
    uint32_t worker_ctx_thread_id;
    uint32_t worker_ctx_first_dword_before;
    uint32_t worker_ctx_first_dword_after_init;
    uint32_t worker_ctx_first_dword_after_tid;
    uint32_t ptd_field_14_before, ptd_field_14_after;
    uint32_t ptd_field_5c_before, ptd_field_5c_after;
    uint32_t ptd_field_68_before, ptd_field_68_after;
    uint32_t ptd_field_6c_before, ptd_field_6c_after;
    uint32_t ptd_field_70_before, ptd_field_70_after;
    uint32_t ptd_byte_c8_after, ptd_byte_14b_after;
    unsigned char worker_ctx_before[0x214];
    unsigned char worker_ctx_after_init[0x214];
    unsigned char worker_ctx_after_tid[0x214];
    int startup_after_fls_init;
    int initterm_entered;
    int ioinit_entered;
    int setargv_entered;
    int setenvp_entered;
    int env_expand_entered;
    int cinit_entered;
    int cmdline_scan_entered;
    int winmain_call_reached;
    int winmain_call_stopped;
    int getcommandlinea_returned;
    int getmodulefilenamea_returned;
    int getstdhandle_returned;
    int getfiletype_returned;
    int sethandlecount_returned;
    int interlockedincrement_returned;
    int critical_section_entered_by_original;
    int critical_section_left_by_original;
    int critical_section_deleted_by_original;
    uint32_t last_error_value;
    B04LockSelfTest lock_synthetic;
    B04HeapSelfTest synthetic;
    B04VersionSelfTest version_synthetic;
    B04StorageSelfTest storage_synthetic;
    int thread_fixture_done[3];
    int thread_fixture_pass[3];
    int thread_fixture_r[3];
    int thread_lifecycle_done[3];
    int thread_lifecycle_pass[3];
    int thread_lifecycle_r[3];
} B04RunResult;

B04RunResult *b04_probe_run(void (*entry)(void), const B04Range *ranges,
                           size_t range_count, uint32_t entry_esp,
                           uint32_t entry_ebp);
B04HeapSelfTest b04_heap_selftest(void);
B04VersionSelfTest b04_version_selftest(void);
B04StorageSelfTest b04_storage_selftest(void);
B04MovieShimSelfTest b04_movie_shim_selftest(void);
int b04_guest_module_lookup(const char *name, uint32_t *token, int *is_main,
                            uint64_t *native, int *native_ok);
int b04_guest_proc_lookup(uint32_t module_token, const char *symbol,
                          uint32_t *thunk_va, uint64_t *native,
                          int *native_resolved, int *implemented);
void b04_unsupported_crt_call(uint32_t target, uint32_t site);
void b04_crt_calloc_entry(void);
void b04_memcpy_entry(void);
void b04_strchr_entry(void);
void b04_mb_first_char_entry(void);
void b04_direct3d_create9_entry(void);
void b04_directdraw_create_entry(void);
void b04_trace_regs(const char *tag);
void b04_trace_stack(const char *tag);
void b04_trace_obj(const char *tag, uint32_t ptr);
void b04_trace_axis(const char *tag, uint32_t ptr);
void b04_trace_cstr(const char *tag, uint32_t ptr);
void b04_trace_gamma(const char *tag, uint32_t esp_v);
void b04_trace_double(const char *tag, uint32_t esp_v);
uint32_t b04_ftol2_convert(double value);
void b04_ftol2_sse_entry(void);
void b04_pow_entry(void);
void b04_trace_sound_target(void);
void b04_dsound_create_entry(void);
int b04_dsound_shim_dispatch(uint32_t target, uint32_t saved_esp, uint32_t site);
/* Portable no-COM movie shim for the guest function at 0x469190.  Returns 1
 * when the call was consumed (the caller must then return with EAX = 0). */
int b04_movie_shim_take(void);
enum { T08_ABI=1, T08_VM=2, T08_DISPATCH=4, T08_MEASURE=8, T08_VERIFY=16, T08_ROWS=32 };
#define T08_SCOPES(X) \
    X(UPDATE, b04_frame_update) \
    X(RENDER, b04_frame_render) \
    X(PRESENT, b04_frame_present) \
    X(PRESENT2, b04_frame_present2) \
    X(OBJECT, b04_object_flag_415DA0) \
    X(ANIM, b04_frame_update_c) \
    X(WAIT, b04_worker_frame_wait) \
    X(CMD, b04_worker_script_commands) \
    X(LOOKUP, b04_worker_script_lookup) \
    X(TOKEN, b04_worker_script_tokenize) \
    X(EVAL, b04_worker_script_eval) \
    X(TREE, b04_object_tree_resolve_path) \
    X(A2, b04_blit_A2_41A510) \
    X(C2, b04_blit_C2_42B320) \
    X(F, b04_blit_F_425BA0) \
    X(D2, b04_blit_D2_41DF90) \
    X(FADE, b04_draw_421BD0) \
    X(SPRITE, b04_draw_422EC0) \
    X(WMO, do_wait_for_multiple_objects) \
    X(WSO, do_wait_for_single_object) \
    X(SLEEP, do_sleep) \
    X(VALUE, b04_worker_script_parse_value) \
    X(EXEC, b04_worker_script_exec) \
    X(REC, b04_save_record_full) \
    X(EXPR, b04_worker_script_value_eval) \
    X(MAT, b04_render_489DE0) \
    X(MCOPY, b04_render_489D80) \
    X(SETUP, b04_render_48A160) \
    X(EDGE, b04_render_48A300) \
    X(PATH, b04_script_path) \
    X(NUM, b04_numeric_scan) \
    X(FILL, b04_memset) \
    X(TIMER, b04_frame_timer) \
    X(UPA, b04_frame_update_a) \
    X(UPB, b04_frame_update_b) \
    X(RECT, b04_present_rects) \
    X(BOUNDS, b04_render_48A8E0) \
    X(TWEEN, b04_scene_449930) \
    X(ACT, b04_action_method_430DE0) \
    X(FX, b04_texture_460530) \
    X(TRANS, b04_scene_45A160) \
    X(TRANS2, b04_scene_45A290) \
    X(FTOL, b04_crt_ftol_indirect) \
    X(FILESCAN, b04_save_file_scan) \
    X(THUMB, b04_save_thumbnail_init) \
    X(NAMEHASH, b04_path_tail_helper) \
    X(NAMECMP, b04_path_compare) \
    X(STRES, b04_crt_free_wrapper) \
    X(STRSTR, b04_strstr) \
    X(SLOCK, b04_service_lock) \
    X(SUNLOCK, b04_service_unlock) \
    X(UPDCLIP, b04_renderer_update_clip) \
    X(MOVE, b04_memcpy_entry) \
    X(M16IMG, b04_m16_try_image)
#define T08_ENUM(id,fn) T08_S_##id,
enum { T08_SCOPES(T08_ENUM) T08_COUNT };
#undef T08_ENUM
void b04_t08_enter(unsigned id);
void b04_t08_leave(unsigned id);
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
extern unsigned b04_fill_enabled;
int b04_special_fill(void (*original)(void));
#define B04_FILL_TRY(id,body) do { if (T08_S_##id==T08_S_FILL && b04_fill_enabled && b04_special_fill(body)) return; } while(0)
#else
#define B04_FILL_TRY(id,body) ((void)0)
#endif
#define T08_WRAP(id,fn) \
    static void fn##_t08_body(void); \
    void fn(void) { \
        if (unlikely(b04_t08_flags & T08_MEASURE)) { \
            b04_t08_enter(T08_S_##id); \
            fn##_t08_body(); \
            b04_t08_leave(T08_S_##id); \
        } else { B04_FILL_TRY(id,fn##_t08_body); fn##_t08_body(); } \
    } \
    static void fn##_t08_body(void)
extern unsigned b04_t08_flags;
#include "host/t13.h"
#include "host/t30a.h"
#include "host/t14_add.h"
void b04_t08_call_enter(uint32_t *expected,uint32_t sp,unsigned tid,uint32_t site);
void b04_t08_init(void);
void b04_t08_report(void);
void b04_trace_call(uint32_t target, uint32_t ret, uint32_t esp_v);
void b04_trace_ret(uint32_t popped, uint32_t esp_before);
void b04_trace_stage(const char *tag);
void b04_trace_boot(const char *tag);
void b04_trace_engine_shutdown(void);
void b04_trace_display_destroy(void);
void b04_trace_png_destroy(void);
void b04_watch_arm(uint32_t addr, uint32_t value);
void b04_trace_epilogue(void);
void b04_set_pc(uint32_t pc);
void b04_probe_script_arena(uint32_t loop, uint32_t esi_v, uint32_t eax_v, uint32_t esp_v);
void b04_probe_engine_fallback(uint32_t ebp, uint32_t eax_v, uint32_t esi_v, uint32_t ecx_v, uint32_t edi_v, uint32_t esp_v);
void b04_probe_lookup_state(const char *where, uint32_t ebp, uint32_t eax_v, uint32_t ecx_v, uint32_t edx_v, uint32_t esi_v, uint32_t edi_v, uint32_t esp_v);
void b04_probe_lookup_begin(uint32_t base, uint32_t esp_v);
void b04_probe_lookup_step(uint32_t node);
void b04_probe_lookup_end(uint32_t result);
void b04_probe_lookup_entry(uint32_t eax_v, uint32_t esp_v, uint32_t ebp);
void b04_dump_pc_ring(void);
int b04_live_format(char *buf, size_t cap);
/* PLANB-53 Batch 2: provenance of the 0x534818 render gate (see b04_probe.c). */
int b04_gate_format(char *buf, size_t cap);
unsigned b04_frame_count(void);

/* ---- PLANB-55 M0: low-overhead boot bucket profiler -------------------
 *
 * One small per-thread counter block (registered lazily on first use) and a
 * fixed bucket table.  A scope costs two monotonic clock reads and a few TLS
 * accesses; nothing is written to the SD card or the console per call, and
 * no diagnostic PC trapping is enabled.  Nesting is tracked with a per-thread
 * scope stack, so every bucket reports both inclusive time and exclusive
 * (self) time = inclusive - time spent in instrumented children.
 *
 * The two boot segments are marked from the frame classifier below:
 *   seg 1  process entry -> first white splash (CSA)
 *   seg 2  white splash  -> first content frame after the render gate opens
 *          (Title CG; the 6-button Main Menu follows it).
 * A compact `P2SEG`/`P2TOP` summary is emitted at each boundary and profiling
 * freezes after segment 2 unless sdmc:/muramasa/b04-p2.txt (Win64:
 * B04_P2_KEEP=1) asks to keep it running.  sdmc:/muramasa/b04-p2-off.txt
 * (Win64: B04_P2=0) disables it entirely, so every measurement is an A/B
 * against the same binary. */
enum {
    B04_P2_GCFG = 0,     /* b04_worker_config_var        0x462730 */
    B04_P2_GTOK,         /* b04_worker_script_tokenize   0x472E50 */
    B04_P2_GBAL,         /* b04_config_block_balance     0x414690 */
    B04_P2_GAFR,         /* b04_archive_find_record      0x473990 */
    B04_P2_GPNG,         /* b04_png_decode_entry         0x49CA40 */
    B04_P2_GJPG,         /* b04_jpeg_read_scanlines      0x4903D0 */
    B04_P2_GOGGOPEN,     /* b04_sound_ogg_open */
    B04_P2_GOGGREAD,     /* b04_sound_ogg_read */
    B04_P2_GGETPTD,      /* b04_getptd_entry             0x4D9F98 */
    B04_P2_GTLSGET,      /* TlsGetValue */
    B04_P2_GGETLERR,     /* GetLastError */
    B04_P2_GSETLERR,     /* SetLastError */
    B04_P2_NPA_READ,     /* .npa payload read (private handle, disk) */
    B04_P2_NPA_DIR,      /* .npa directory read + index build */
    B04_P2_ZLIB,         /* uncompress() outer inflate */
    B04_P2_HORIZ,        /* horizontal script rewrite */
    B04_P2_PNG_FILTER,   /* native png_filter_row */
    B04_P2_JPEG_IDCT,    /* native jpeg_idct_islow */
    B04_P2_OGG_OPEN,     /* host stb_vorbis open */
    B04_P2_OGG_PCM,      /* host stb_vorbis read */
    B04_P2_WAIT,         /* guest WaitForSingle/MultipleObjects */
    B04_P2_SLEEP,        /* guest Sleep */
    B04_P2_MUTEX,        /* b04_obj_lock() acquisition wait */
    B04_P2_PRESENT_GUEST,/* guest frame -> staging copy */
    B04_P2_PRESENT_BEGIN,/* Switch framebufferBegin */
    B04_P2_PRESENT_SCALE,/* Switch 4:5 scale */
    B04_P2_PRESENT_END,  /* Switch framebufferEnd */
    B04_P2_AUDIO_MIX,    /* b04_audio_mix_stereo_s16 */
    /* PLANB-55 M5 measurement buckets: one per JPEG decode stage, so the
     * 8.4 s `jpeg_scanlines_4903D0` bucket can be split by measured time
     * instead of guessed from the lifted source. */
    /* PLANB-55 M5: JPEG decode split.  The full per-PC histogram
     * (B04_PROF_HIST=2) ranked the lifted blocks of every decoder stage; the
     * five below own almost all of the 8.4 s `jpeg_scanlines_4903D0` bucket,
     * so each one is timed directly while the native work is developed. */
    B04_P2_JCOEF,        /* 0x494020 coefficient controller inner loop */
    B04_P2_JMERGE,       /* 0x4968F0 3-component row merge             */
    B04_P2_JUPSAMP,      /* 0x493DA0 upsample/frequency stage          */
    B04_P2_JHOT,         /* 0x496EC0 second hot decode loop            */
    B04_P2_JROWW,        /* 0x466D60 decode row -> surface writer      */
    B04_P2_COUNT
};
void b04_p2_enter(uint32_t bucket);
void b04_p2_leave(uint32_t bucket);
/* First line of main(): entry clock, build id, segment 1 start. */
void b04_p2_boot_entry(const char *build_id);
/* A named boot milestone (selftests_done, probe_run, guest_returned, ...). */
void b04_p2_milestone(const char *stage);
/* Manual sample for work that is not delimited by enter/leave on the same
 * thread (the Switch presenter thread reports its display phases this way). */
void b04_p2_add(uint32_t bucket, uint64_t us, uint32_t calls);
void b04_p2_set_main_thread(void);
/* Marks the calling host thread (presenter/audio/monitor/input) as non-main so
 * its exclusive time never enters the main-thread "unaccounted" figure. */
void b04_p2_host_thread(void);
void b04_p2_segment_mark(uint32_t segment, const char *name);
int  b04_p2_report(uint32_t segment, const char *name);
/* Exact gate transitions (RESET = closed, SET = open) for the summary. */
int  b04_p2_gate_format(char *buf, size_t cap);
/* Called once per presented guest frame with the real BGRA surface.  Cheap
 * 16x16 sampling only while the profiler is live; classifies the boot
 * screens and emits the P2_PHASE boundary lines. */
void b04_p2_frame_sample(const uint8_t *bgra, uint32_t w, uint32_t h,
                         uint32_t pitch, uint32_t frame);
int  b04_p2_live(void);
/* ---- PLANB-55 M1: audio phase continuity + mixer telemetry ----------- */
/* 4 consecutive 1024-frame refills of a 44100 Hz sine at 48000 Hz must be one
 * continuous signal: no repeated or skipped source samples at the joins. */
int  b04_audio_mix_selftest(void);
/* voices/calls/written frames/resets since boot; used by AUDIO_OUT_STATS. */
void b04_audio_mix_stats(uint32_t *voices, uint64_t *calls,
                         uint64_t *written_frames, uint32_t *resets,
                         uint32_t *last_phase_error);
void b04_audio_mix_telemetry(uint64_t *total_us, uint64_t *max_us);
/* PLANB-NS1 (stutter #1): DirectSound buffer registry telemetry.  `count` is
 * the high-water slot count of the mixer list, `retired` how many buffers were
 * dropped on IUnknown::Release, `full` whether the registry ever overflowed
 * (an overflow would silence new sounds and park their stream worker). */
void b04_audio_buffer_stats(uint32_t *count, uint32_t *retired,
                            uint32_t *full);
/* ---- PLANB-55 M1: input telemetry ------------------------------------ */
/* Called by the Switch pad/touch sampler for the first few events so a real
 * console run shows: connected style, button edge, cursor, posted message,
 * and (from the message dispatcher) that the guest consumed it. */
void b04_input_pad_note(uint64_t style, uint64_t buttons_down,
                        uint64_t buttons_pressed, int32_t x, int32_t y,
                        int touch, uint32_t posted_msgs);
unsigned b04_input_pad_post_count(void);
unsigned b04_input_pad_consume_count(void);

/* ---- PLANB-49 T3/T4: native C replacements for hot lifted leaves ------
 *
 * Each b04_nat_*() below is a complete, semantically identical C
 * implementation of the lifted guest function named in its comment.  The
 * generated function keeps its original body; b04_native_leaves_apply.py
 * inserts one guarded line at its top:
 *
 *     if (b04_native_leaves_enabled) { b04_nat_xxx(); return; }
 *
 * so B04_NATIVE_LEAVES=0 restores the lifted path at run time for an A/B
 * comparison of the exact same binary.  Every implementation reproduces the
 * original calling convention, arg slots, return register value, callee-saved
 * registers and guest-stack effect (the RET pop) from the lifted code it
 * replaces; nothing else is observable. */
extern int b04_native_leaves_enabled;
extern int b04_m16_mode;
uint64_t b04_m16_begin(void);
int b04_m16_try_image(uint32_t file, uint32_t obj);
void b04_m16_end_image(uint32_t file, uint32_t obj, uint64_t start);
int b04_m16_literal(void);
int b04_m16_classify(void);
void b04_m16_decision(int expected,int actual);
void b04_m16_report(const char *stage);
void b04_m16_shutdown(void);
/* PLANB NS1 playability item 1: native PNG/JPEG decoder at 0x464DD8. */
int b04_natimg_try_image(uint32_t file, uint32_t obj);
void b04_natimg_verify_image(uint32_t file, uint32_t obj);
void b04_natimg_report(const char *stage);
/* PLANB T25 opt-in diagnostic and native-path exports. */
int b04_t25_gpu_enabled(void);
void b04_t25_flush(void);
void b04_t25_frame_publish(uint32_t frame);
void b04_t25_frame_submit(uint32_t seq, uint64_t ready, uint64_t end);

/* PLANB-56 NS1 playability: condition-variable wait engine counters
 * (`SYNC_CV_STATS`: waits / wakes / timeouts per domain, per-thread waits). */
int  b04_sync_cv_format(char *buf, size_t cap);
void b04_sync_cv_report(const char *stage);
void b04_natimg_init(void);
/* PLANB T04-R: low-overhead nested-stack entry/exit timing (opt-in, default off). */
enum {
    T04R_T_TEXT = 0,        /* b04_movie_465B10              0x465B10 */
    T04R_T_SCRIPT_PATH,     /* b04_script_path               0x462600 */
    T04R_T_SCRIPT_CALLBACK, /* b04_script_callback           0x462594 */
    T04R_T_SCRIPT_EVAL,     /* b04_worker_script_eval        0x438820 */
    T04R_T_OBJECT_PATH,     /* b04_object_tree_resolve_path  0x44C6F0 */
    T04R_T_COUNT
};
extern int b04_t04r_gate;
void b04_t04r_enter(uint32_t target);
void b04_t04r_leave(uint32_t target);
void b04_t04r_unwind(void);
void b04_t04r_wait_req(uint32_t kind);
void b04_t04r_wait_deadline(uint32_t ms);
void b04_t04r_wait_res(uint32_t kind);
void b04_t04r_text_input(uint32_t a1, uint32_t a2);
void b04_t04_report(const char *stage);
/* PLANB T04-S: 0x465B10 outer-loop breakdown + conditional native-C main loop.
 * Default OFF; enabled by sdmc:/muramasa/b04-t04s.txt or B04_T04S
 * (off | prof | native | verify). */
enum {
    T04S_MODE_OFF = 0,
    T04S_MODE_PROF = 1,
    T04S_MODE_NATIVE = 2,
    T04S_MODE_VERIFY = 3
};
enum {
    T04S_S_ICALL = 0,
    T04S_S_465EA0,
    T04S_S_464EA0,
    T04S_S_465770,
    T04S_S_MAINLOOP,
    T04S_S_POST,
    T04S_S_COUNT
};
extern int b04_t04s_gate;
int b04_t04s_requested_mode(void);
void b04_t04s_arm(void);
void b04_t04s_enter(uint32_t a1, uint32_t a2);
void b04_t04s_leave(void);
void b04_t04s_sec_begin(uint32_t sec);
void b04_t04s_sec_end(uint32_t sec);
void b04_t04s_main_begin(uint32_t obj, uint32_t factor);
int b04_t04s_main_hook(uint32_t obj, uint32_t factor);
int b04_t04s_local_ebp_valid(void);
uint32_t b04_t04s_local_ebp(void);
void b04_t04s_main_end_hook(void);
void b04_t04s_count_outer(void);
void b04_t04s_count_row(void);
void b04_t04s_count_post_row(void);
void b04_t04s_count_post_col(void);
void b04_t04s_dump_window(const char *window);
extern int b04_m11_runs_enabled;
extern int b04_m11_runs_verify;
void b04_m11_check_run(uint32_t dst);
uint32_t b04_m11_ascii_run(uint32_t dst);
void b04_nat_sse_zero_blocks(void);        /* 0x4E6169  SSE 128-byte zero loop */
void b04_nat_crt_string_list(void);        /* 0x4D26E8  strncmp(s1, s2, n) */
void b04_nat_config_line_scan(void);       /* 0x414730  config/script line scan */
void b04_nat_path_compare(void);           /* 0x414840  path equality (edx, ecx) */
void b04_nat_mbctombc_char_type(void);     /* 0x4DB19A  CP936 lead-byte test */
void b04_nat_memset_aligned(void);         /* 0x4675C0  aligned memset */
int  b04_nat_worker_script_lookup(void);   /* 0x4130A0  script node lookup */
/* PLANB-50 B3b: the three software blitters.  Each returns 1 when it handled
 * the whole call and 0 when it declined an unhandled variant, in which case
 * the lifted body below the dispatch line runs unchanged.  Declination is
 * therefore always bit-exact by construction. */
int  b04_nat_blit_C2(void);                /* 0x42B320  mul/blend  sprites */
int  b04_nat_blit_A2(void);                /* 0x41A510  additive sprites  */
int  b04_nat_blit_F(void);                 /* 0x425BA0  alpha blend     */
/* PLANB-50 B4: the remaining boot-time hot spots.  png_filter_row and
 * jpeg_idct_islow decline (return 0) when the row/block they would touch is
 * not provably inside one mapped guest range, and are verified against their
 * lifted bodies in b04_native_leaves_selftest().  ptd_locale_bind is "void"
 * style because its locale == 0 path already made nested guest calls. */
/* PLANB-52: the three per-frame culprits from the Step 1 profile.  All
 * "int" style: a row the native walk cannot prove (negative descA bias that
 * runs the guest's 64-bit CRT divide, mode != 0, a destination or source
 * span that is not one mapping, or a row narrower than the guest's own
 * do/while tail can represent) returns 0 before writing one guest byte, so
 * the lifted body runs from the untouched entry state. */
int  b04_nat_draw_421(void);               /* 0x421BD0  lerp sprite blit  */
int  b04_nat_blit_D2(void);                /* 0x41DF90  tinted sprite blit */
int  b04_nat_draw_422(void);               /* 0x422EC0  bilinear draw     */
int  b04_nat_renderer_clear_surface(void); /* 0x48CA00  256 B zero fill    */
int  b04_nat_png_filter_row(void);         /* 0x4A6DE0  PNG row unfilter */
int  b04_nat_jpeg_idct_islow(void);        /* 0x49B250  IJG islow IDCT    */
int  b04_nat_jpeg_ycc_rgb(void);          /* 0x4968F0  YCC->RGB row       */
/* PLANB-55 M4: the core the kernel actually scheduled the first guest threads
 * on (diagnostics only; 0xFFFFFFFF until a guest thread has run). */
extern volatile uint32_t b04_diag_guest_core;
void b04_nat_ptd_locale_bind(void);        /* 0x4D18D2  CRT locale bind   */
/* PLANB-55 Batch 2 (M2 + M3): the five Segment 1 boot culprits from the M0
 * profile.  All "int" style -- an uninitialised CRT PTD, a config-table miss,
 * a text span that is not one mapping or an armed access recorder makes them
 * answer 0 with every guest byte and register untouched. */
int  b04_nat_worker_config_var(void);      /* 0x462730  '#'/'$' config scan */
int  b04_nat_archive_find_record(void);    /* 0x473990  archive node acquire */
int  b04_nat_worker_script_tokenize(void); /* 0x472E50  script tokeniser */
int  b04_nat_config_block_balance(void);   /* 0x414690  brace/quote balance */
int  b04_nat_getptd_entry(void);           /* 0x4D9F98  CRT _getptd() */
/* The lifted bodies, so the differential mode can run native and lifted on
 * the same call and compare the pixels byte for byte. */
void b04_blit_C2_42B320(void);
void b04_blit_A2_41A510(void);
void b04_blit_F_425BA0(void);
void b04_draw_421BD0(void);
void b04_blit_D2_41DF90(void);
void b04_draw_422EC0(void);
/* One line of coverage/proof evidence for the run reports. */
int  b04_blit_format(char *buf, size_t cap);
void b04_d2v3_report(void);
void b04_t07_report(void);
/* PLANB-50 B4: append one report line to sdmc:/muramasa/b04-console.txt so a
 * Ryujinx run leaves durable evidence (no-op on Win64). */
void b04_sw_evidence(const char *text);
/* PLANB-M15-1: shared serialisation point for every sd-card file operation
 * (evidence line, collector CSV checkpoint, calibration table). */
void b04_evidence_lock(void);
void b04_evidence_unlock(void);
void b04_probe_lookup_native(uint32_t base, uint32_t esp_v, unsigned long steps,
                             uint32_t last, uint32_t result);
/* Compact multi-line boot status for the console loading overlay (no guest
 * memory is touched; every field is an already-published counter). */
int b04_boot_status_format(char *buf, size_t cap);
/* Installed by the Switch host: samples the controller and can post
 * scripted input.  Called from the guest's own blocking message wait so
 * it always runs on a guest thread (guest-memory helpers longjmp to the
 * calling thread's stop point). */
void b04_host_input_pump(void);
/* PLANB-56: milliseconds until the host input source (Switch scripted
 * auto-advance) needs the message pump again, 0xFFFFFFFF when idle.  Lets the
 * GetMessageA condvar wait sleep through an idle message queue. */
uint32_t b04_host_input_next_due_ms(void);
#ifdef __SWITCH__
int b04_thread_stack_format(char *buf, size_t cap);
#endif
#define B04_SET_PC(pc) b04_set_pc_fast(B04_CPU, (uint32_t)(pc))
void b04_trace_heapcall(uint32_t target);
void b04_trace_heap_alloc(void);
void b04_trace_zalloc(void);
void b04_trace_alloc(void);
void b04_trace_updatewindow(uint32_t arg, uint32_t eax_value);
uint32_t b04_parity8(uint32_t value);
void b04_archive_progress(uint32_t index, uint32_t pc);
void b04_archive_stage(uint32_t stage);
void b04_texture_load_entry(void);
void b04_ftol_entry(void);
void b04_fsin_entry(void);
void b04_log10_entry(void);
void b04_trace_memset_entry(void);
void b04_thread_create_unsupported(void);
void b04_thread_context_fixture(void);
void b04_thread_lifecycle_fixture(void);
void b04_fcos_entry(void);
void b04_snprintf_entry(void);
void b04_file_cache_lookup(void);
void b04_file_disk_open_probe(void);
void b04_crt_write_entry(void);
void b04_crt_fopen_entry(void);
void b04_crt_fread_entry(void);
void b04_crt_fwrite_entry(void);
void b04_crt_fseek_entry(void);
void b04_crt_ftell_entry(void);
void b04_crt_fclose_entry(void);
void b04_crt_realloc_entry(void);
void b04_crt_mbslen_entry(void);
void b04_crt_ismbblead_l_entry(void);
void b04_crt_alldiv_entry(void);
void b04_crt_allmul_entry(void);
void b04_crt_allshr_entry(void);
void b04_crt_getenv_entry(void);
void b04_crt_exit_entry(void);
void b04_crt_itoa_entry(void);
void b04_trace_frame_event(const char *name);
void b04_host_present_frame(const uint8_t *bgra, uint32_t width, uint32_t height,
                            uint32_t pitch, uint32_t frame_index);
void b04_host_present_frame_va(uint32_t pix_va, const uint8_t *bgra, uint32_t width,
                               uint32_t height, uint32_t pitch, uint32_t frame_index);
uint32_t b04_t15_skip_4130a0(uint32_t node, uint32_t target_va);
uint32_t b04_t15_take_4130a0_hit(uint32_t *out_flag);
extern int b04_t39_fast_on;
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)
extern unsigned b04_s29_flags;
extern unsigned b04_s30_mode;
uint32_t b04_s30_step(unsigned kind,uint32_t va,uint32_t aux,uint32_t sp);
uint32_t b04_s29_arm(uint32_t node,uint32_t n,uint32_t value,uint32_t sp);
void b04_s29_done(uint32_t node,uint32_t n,uint32_t end,uint32_t addr,uint32_t value,uint32_t sp);
#endif
extern unsigned b04_s7_scan;
typedef struct {
    uint8_t *trial;
    const uint8_t *actual;
    uint32_t bytes,a,b;
} B04S9Trial;
extern unsigned b04_s9_mode;
uint32_t b04_s9_upload(B04S9Trial *,uint32_t,uint32_t,uint32_t);
uint32_t b04_s9_action(B04S9Trial *,uint32_t);
void b04_s9_check(B04S9Trial *,unsigned,uint32_t,uint32_t,uint32_t);

#define B04_S8_COLS 128u
typedef struct {
    uint32_t width, word, extra;
    uint8_t *gray, *pixel;
    uint8_t g[B04_S8_COLS], p[4*B04_S8_COLS];
} B04S8Trial;
extern unsigned b04_s8_glyph_mode;
uint32_t b04_s8_glyph_prefix(B04S8Trial *,unsigned,uint32_t,uint32_t,uint32_t,
                             uint32_t,uint32_t *,uint32_t *);
void b04_s8_glyph_check(B04S8Trial *,uint32_t,uint32_t,uint32_t);
uint32_t b04_s7_last_plain(uint32_t ptr, uint32_t ctx, uint32_t sp, int inner);
void b04_s7_report(void);
extern int b04_t18_ref_on;
void b04_t18_ref_init(void);
void b04_t18_ref_sha256_hex(const uint8_t *data, size_t len, char out_hex[65]);
void b04_t18_ref_note_nss(const char *req_path, const char *resolved,
                          uint32_t data_va, uint32_t rewritten_size,
                          const char *raw_sha256, uint32_t raw_size);
void b04_t18_ref_cfg_enter(uint32_t ret_va, uint32_t arg0_va, uint32_t arg1_va,
                           uint32_t arg2_va, uint64_t *out_token);
void b04_t18_ref_cfg_leave(uint64_t token, uint32_t arg0_va);
uint32_t b04_t18_ref_eval_enter(uint32_t ctx_va, uint32_t cursor_before,
                                uint32_t cursor_after, uint32_t buf_va,
                                uint32_t stmt_len, uint64_t *out_t0);
void b04_t18_ref_eval_leave(uint32_t eval_idx, uint64_t t0_us, int returned);
void b04_t18_ref_glyph(uint32_t ch, uint32_t format, uint32_t tid, uint32_t pc);
void b04_t18_ref_present(const uint8_t *bgra, uint32_t width, uint32_t height,
                         uint32_t pitch, uint32_t frame_index);
void b04_t18_ref_input(const char *dev, uint32_t code, int down, int32_t x, int32_t y);
void b04_t18_ref_wait(int is_wmo, uint32_t pc, uint32_t caller,
                      uint32_t obj_token, uint32_t req_ms,
                      uint32_t ret, uint64_t elapsed_us);
void b04_t18_ref_finish(void);
extern int b04_t39_real_mode;
extern int b04_t39_fast_eval;
int b04_t39_objpath_try(void);
void b04_t39_real_init(void);
int  b04_t39_real_on_cfg_473280(uint32_t entry_esp, uint32_t ret_va, uint32_t arg0_va, uint32_t arg1_idx, uint32_t arg2_va);
int  b04_t39_real_try_eval_438820(uint32_t ctx_va, uint32_t cur_before, uint32_t cur_after, uint32_t buf_va, uint32_t buf_len, uint32_t scratch_esp, uint32_t *out_eax);
int  b04_t39_ar52_texture_load_try(void);
void b04_t39_real_on_glyph(uint32_t ch, uint32_t fmt, uint32_t tid);
void b04_t39_real_on_input(int button, int down);
void b04_t39_real_on_key(uint32_t vk, int down);
void b04_t39_real_on_input_ex(int source, int code, int down);
void b04_t39_real_snapshot_emit(int is_exit);
void b04_t39_real_watchdog_snapshot(void);
void b04_t39_real_finish(void);
void b04_t15_slist_invalidate(void);
int b04_t15_remap_47499a(uint32_t base_va, uint32_t *io_esi, uint32_t *out_eax);
int b04_t15_find_47259a(uint32_t *io_esi, uint32_t key_va, uint32_t want_len);
int b04_t15_find_45fef1(uint32_t *io_edi, uint32_t key_va, uint32_t *out_eax);
int b04_nat_mbbtombc_lead(void);
int b04_t15_blit_428057(uint32_t dst_va, uint32_t src_va, uint32_t count8, uint32_t alpha16);
/* PLANB-50 B3a: presentation is handed to a host thread, so the guest-side
 * watchdog needs a way to ask the host how the display pipeline is doing
 * without touching any guest or libnx state.  Implemented by switch_main.c
 * (real counters) and by a stub in b04_probe.c on Win64. */
void b04_host_present_stats(uint32_t *seq, uint32_t *presents,
                            uint32_t *drops, uint32_t *phase);
/* PLANB-56 M12: true frame-delivery accounting.  `drops` is the producer-side
 * count (no FREE slot at publish) and `overw` the consumer-side mirror (a
 * READY slot superseded before the presenter claimed it).  Both are cumulative
 * since boot; the ring stores per-frame deltas.  Win64 has no staging ring and
 * publishes synchronously, so it reports 0/0 and `submitted` still comes from
 * the real present call. */
void b04_host_stage_delivery(uint32_t *drops, uint32_t *overw);
/* PLANB-56 M12: render-gate (guest global 0x534818) closed time in real
 * microseconds.  `closed_since_us` is 0 while the gate is open, exactly like
 * the millisecond pair the GATE line prints. */
extern volatile uint64_t b04_diag_gate_closing_us;
extern volatile uint64_t b04_diag_gate_closed_since_us;
/* PLANB-56 M12: the two guest waits that the baseline `blk=` line could only
 * sum.  `pace` counts the frame thread's own 16 ms poll at 0x4809A2 (the
 * deliberate 0x4809A0 pacing loop); `gatewait` counts a blocking wake at the
 * render gate (0x44B390 / 0x44B40F).  Both are cumulative milliseconds. */
extern volatile uint64_t b04_diag_blk_ms_pace;
extern volatile uint64_t b04_diag_blk_ms_gatewait;
/* PLANB-56 M12 Phase 1: single-boot multi-window per-frame ring.
 *
 * `b04_ring_publish` is called once per real guest canvas from the one place
 * both platforms present through.  It costs one RAM row while a window is
 * open and nothing at all otherwise.  `b04_ring_deliver` is called by the
 * Switch presenter after framebufferEnd() (so `submitted` and `changed` are
 * facts, not inferences), `b04_ring_deliver_direct` by the Win64 host where
 * publication and presentation are the same call. */
void b04_ring_publish(const uint8_t *bgra, uint32_t w, uint32_t h,
                      uint32_t pitch, uint32_t guest_seq, int path);
void b04_ring_deliver(uint32_t guest_seq, uint32_t host_wait_us,
                      uint32_t host_present_us, int submitted);
void b04_ring_deliver_direct(uint32_t guest_seq);

/* Real dual-target stereo mixer.
 *
 * Mixes every playing shim IDirectSoundBuffer (16-bit stereo guest PCM, the
 * 44100 Hz DirectSound rate the game configures) into interleaved int16 LR
 * frames, linearly resampling to out_rate when the device rate differs
 * (Switch audout runs at 48000 Hz).  The same call feeds the Win64 waveOut
 * thread and the libnx audout thread, so both hosts hear the same mix. */
void b04_audio_mix_stereo_s16(int16_t *out_lr, uint32_t frame_count,
                              uint32_t out_rate);

/* Dual-target live input.  Both hosts (Win64 window procedure, Switch pad)
 * funnel through these three entry points so the guest sees exactly one
 * authoritative cursor and key state plus the real window messages. */
void b04_input_set_cursor(int32_t x, int32_t y);
void b04_input_mouse_button(int button, int down, int32_t x, int32_t y);
void b04_input_key(uint32_t vk, int down);
int b04_input_key_selftest(void);
void b04_input_get_cursor(int32_t *x, int32_t *y);
void b04_input_trace_stage(const char *tag);
int b04_ui_scene_mode(void);
void b04_ui_scene_pop_saveload(void);
void b04_thread_stats_report(void);
/* PLANB-48 opt-in profiler (B04_PROF=1).  No-op when disabled. */
void b04_prof_dump(const char *tag);
void b04_ov_open_callbacks(void);
void b04_ov_streams(void);
void b04_ov_info(void);
void b04_ov_pcm_total(void);
void b04_ov_pcm_tell(void);
void b04_ov_read(void);
void b04_ov_pcm_seek(void);
void b04_ov_clear(void);
void b04_npa_name_hash(void);
void b04_npa_lookup_entry(void);
void b04_crt_datetime_helper(void);
/* PLANB-49 T5: one line of .npa cache evidence (opens, hits, directory bytes
 * actually read from disk) so a run can prove the repeated archive reads are
 * gone.  Called by both hosts after the guest returns. */
void b04_npa_cache_report(void);
void sub_004D9E25(void);
void b04_crt_init_cs_entry(void);
B04LockSelfTest b04_lock_selftest(void);

typedef struct {
    const char *name;
    const char *source;
    uint32_t major;
    uint32_t minor;
    uint32_t build;
    uint32_t platform_id;
    const char *csd_version;
} B04GuestWindowsProfile;

const B04GuestWindowsProfile *b04_guest_windows_profile(void);
int b04_guest_version_fill(uint8_t *out, uint32_t size);
int b04_range_writable(uint32_t address, size_t width);

static B04_NOINLINE uint8_t *b04_mem8_ptr(uint32_t address) { return b04_mem_ptr(address, 1u); }
static B04_NOINLINE uint16_t *b04_mem16_ptr(uint32_t address) { return (uint16_t *)(void *)b04_mem_ptr(address, 2u); }
static B04_NOINLINE uint32_t *b04_mem32_ptr(uint32_t address) { return (uint32_t *)(void *)b04_mem_ptr(address, 4u); }
static B04_NOINLINE uint64_t *b04_mem64_ptr(uint32_t address) { return (uint64_t *)(void *)b04_mem_ptr(address, 8u); }
static B04_NOINLINE float *b04_mem_float_ptr(uint32_t address) { return (float *)(void *)b04_mem_ptr(address, 4u); }
static B04_NOINLINE double *b04_mem_double_ptr(uint32_t address) { return (double *)(void *)b04_mem_ptr(address, 8u); }
uint8_t b04_read8(uint32_t address);
uint16_t b04_read16(uint32_t address);
uint32_t b04_read32(uint32_t address);
void b04_write8(uint32_t address, uint8_t value);
void b04_write16(uint32_t address, uint16_t value);
void b04_write32(uint32_t address, uint32_t value);
void b04_push32(uint32_t *sp, uint32_t value);
void b04_pop32(uint32_t *sp, uint32_t *dst);
const char *b04_range_name(uint32_t address, size_t width, uint32_t *offset);
void b04_platform_icall(uint32_t target, uint32_t saved_esp, uint32_t site);
void b04_guest_ret_at(uint32_t ret_va, uint32_t restored_ebp, uint32_t extra_bytes);
void b04_guest_ret(uint32_t restored_ebp, uint32_t extra_bytes);
void b04_note_pc(uint32_t pc, const char *what);
void b04_stack_trace(uint32_t tag_pc);
void b04_fp_capture(uint32_t tag_pc);
void b04_worker_ctx_capture(uint32_t guest_va, unsigned which);
void b04_untranslated_branch(uint32_t target);
void b04_untranslated_call(uint32_t target);

typedef union {
    uint64_t u64[2];
    uint32_t u32[4];
    float f32[4];
    double f64[2];
    uint8_t u8[16];
} B04Xmm;
typedef uint64_t B04Mmx;
#ifdef _MSC_VER
#define B04_TLS __declspec(thread)
#else
#define B04_TLS _Thread_local
#endif

/* --- PLANB-49: one thread-local guest CPU state object -------------------
 *
 * The 51 emulated-CPU objects used to be 51 separate _Thread_local
 * variables.  On Switch ARM64 every access then starts with a call to
 * __aarch64_read_tp ("mrs tpidrro_el0; ldr x0,[x0,#504]"), and GCC
 * re-materialised the thread pointer in *every basic block*: 18 970 static
 * call sites and ~622 M dynamic accesses in one boot to the main menu.  All
 * of them now live in one object, so a lifted function can pin the base once
 * (B04_CPU_PIN below) and reach every register with a plain load/store.
 *
 * The layout is deliberate:
 *  - `nx_tls_name_guard` must stay the FIRST member (see the long comment at
 *    its definition in b04_probe.c): it has to cover compiler-TLS offsets 54
 *    and 408 so Ryujinx 1.4.0 KThread.GetThreadName() reads version 0 and a
 *    NULL name pointer instead of dereferencing emulated registers.
 *  - the three non-zero architectural defaults follow it so the .tdata
 *    initialiser stays a plain positional C89 initialiser (MSVC's default C
 *    mode does not accept designated initialisers).
 *  - a prefix of the remaining state shares the first cache line.
 *
 * The members are `r_`-prefixed on purpose: the generated code reaches them
 * through `#define eax g_eax` / `#define g_eax (B04_CPU->r_eax)`, and a member
 * literally named `eax` would recurse through those two macros.
 */
typedef struct {
#ifdef __SWITCH__
    unsigned char nx_tls_name_guard[1024];
#endif
    uint32_t r_eflags;            /* 0x202 */
    uint16_t r_fp_control_word;   /* 0x027F */
    uint16_t r_fp_cc;
    uint32_t r_mxcsr;             /* 0x1F80 */
    uint32_t r_insn_pc;           /* PC of the basic block being executed */
    uint32_t r_eip;               /* guest EIP hand-off (g_pc) */
    uint32_t r_esp, r_ebp, r_seh_ebp;
    uint32_t r_eax, r_ecx, r_edx, r_ebx, r_esi, r_edi;
    uint32_t r_df;
    uint32_t r_expected_ret;
    int r_fp_top;
    int r_fp_cmp;
    int r_thread_id;              /* per-guest-thread slot index */
    double r_fp_stack[8];
    B04Xmm r_xmm[16];
    B04Mmx r_mm[8];
} B04CpuState;

extern B04_TLS B04CpuState g_b04_cpu;

/* Opaque pin: an empty asm with the pointer as a read-write operand stops GCC
 * from treating &g_b04_cpu as a re-materialisable TLS constant, so it keeps
 * the base in a callee-saved register for the whole lifted function instead
 * of re-calling __aarch64_read_tp in every basic block (PLANB-49 T1, measured
 * 1 read_tp per function instead of 1 per block). */
static inline B04CpuState *b04_cpu_state_pin(B04CpuState *cpu)
{
#if defined(__GNUC__) && !defined(_MSC_VER)
    __asm__("" : "+r"(cpu));
#endif
    return cpu;
}
#define B04_CPU_PIN() b04_cpu_state_pin(&g_b04_cpu)

/* Lifted functions (generated/startup_lifted.c) define B04_CPU_LOCAL_CACHE
 * and declare `B04CpuState *const b04_cpu_local = B04_CPU_PIN();` at the top
 * of their body.  Every other translation unit -- b04_probe.c itself, the
 * runtime shims, the hosts -- addresses the one thread-local object directly,
 * which is exactly the pre-PLANB-49 access pattern. */
#if defined(B04_CPU_LOCAL_CACHE)
#define B04_CPU b04_cpu_local
#else
#define B04_CPU (&g_b04_cpu)
#endif

#define g_eax        (B04_CPU->r_eax)
#define g_ebx        (B04_CPU->r_ebx)
#define g_ecx        (B04_CPU->r_ecx)
#define g_edx        (B04_CPU->r_edx)
#define g_esi        (B04_CPU->r_esi)
#define g_edi        (B04_CPU->r_edi)
#define g_ebp        (B04_CPU->r_ebp)
#define g_esp        (B04_CPU->r_esp)
#define g_seh_ebp    (B04_CPU->r_seh_ebp)
#define g_df         (B04_CPU->r_df)
#define g_insn_pc    (B04_CPU->r_insn_pc)
#define g_eflags     (B04_CPU->r_eflags)
#define g_mxcsr      (B04_CPU->r_mxcsr)
#define g_fp_top     (B04_CPU->r_fp_top)
#define g_fp_cmp     (B04_CPU->r_fp_cmp)
#define g_fp_cc      (B04_CPU->r_fp_cc)
#define g_fp_control_word (B04_CPU->r_fp_control_word)
#define g_fp_stack   (B04_CPU->r_fp_stack)
#define g_pc         (B04_CPU->r_eip)
#define g_expected_ret (B04_CPU->r_expected_ret)
#define xmm0  (B04_CPU->r_xmm[0])
#define xmm1  (B04_CPU->r_xmm[1])
#define xmm2  (B04_CPU->r_xmm[2])
#define xmm3  (B04_CPU->r_xmm[3])
#define xmm4  (B04_CPU->r_xmm[4])
#define xmm5  (B04_CPU->r_xmm[5])
#define xmm6  (B04_CPU->r_xmm[6])
#define xmm7  (B04_CPU->r_xmm[7])
#define xmm8  (B04_CPU->r_xmm[8])
#define xmm9  (B04_CPU->r_xmm[9])
#define xmm10 (B04_CPU->r_xmm[10])
#define xmm11 (B04_CPU->r_xmm[11])
#define xmm12 (B04_CPU->r_xmm[12])
#define xmm13 (B04_CPU->r_xmm[13])
#define xmm14 (B04_CPU->r_xmm[14])
#define xmm15 (B04_CPU->r_xmm[15])
#define mm0 (B04_CPU->r_mm[0])
#define mm1 (B04_CPU->r_mm[1])
#define mm2 (B04_CPU->r_mm[2])
#define mm3 (B04_CPU->r_mm[3])
#define mm4 (B04_CPU->r_mm[4])
#define mm5 (B04_CPU->r_mm[5])
#define mm6 (B04_CPU->r_mm[6])
#define mm7 (B04_CPU->r_mm[7])
/* Per-guest-thread slot index (formerly its own thread-local int). */
#define b04_thread_id (B04_CPU->r_thread_id)
#ifdef __SWITCH__
#define b04_nx_tls_name_guard (B04_CPU->nx_tls_name_guard)
#define B04_NX_TLS_GUARD_SIZE 1024u
#endif

/* --- PLANB-49: inline b04_set_pc fast path ------------------------------
 *
 * b04_set_pc() runs once per lifted basic block -- 1.227 G times in one boot
 * to the main menu -- and used to enter an out-of-line function that read two
 * thread-local values (two more __aarch64_read_tp calls), ran three "is this
 * diagnostic enabled?" initialisers and two more function calls, before
 * storing one dword.  The store plus the always-on live progress counters are
 * now inline; everything that only runs for an opt-in PC consumer
 * (B04_PC_TRACE, B04_PROF / B04_PROF_TIME / B04_PROF_HIST, B04_AVATAR_TRACE,
 * B04_NSS_TRACE) moved to b04_set_pc_slow(), reached through one plain-global
 * flag that is 0 in every normal run. */
#define B04_LIVE_MAX 128u
extern volatile uint32_t b04_live_pc[B04_LIVE_MAX];
extern volatile uint64_t b04_live_blocks[B04_LIVE_MAX];
extern int b04_pc_diag_active;
/* PLANB-55 M7: how much per-basic-block bookkeeping b04_set_pc_fast() keeps.
 * The exact PC lives in cpu->r_insn_pc in every mode -- that is what the
 * exception reporter, the import shims, the window procedure and the
 * watchdog read -- so only the *per-thread mirrors* are switchable:
 *
 *   0  legacy (PLANB-54): b04_live_pc[tid] and ++b04_live_blocks[tid].
 *      Selected by B04_FAST_PC=0 for a same-binary A/B.
 *   1  default: b04_live_pc[tid] only.  The watchdog's LIVE line and the
 *      out-of-band dump still name the block each thread is in; the block
 *      counter (a read-modify-write on every block that nothing on the
 *      safety path uses any more, because M7 moved the mutex watchdog to
 *      its own heartbeat) is gone.
 *   2  B04_FAST_PC=2: nothing but cpu->r_insn_pc.
 *
 * A diagnostic that reads b04_live_blocks[] (B04_PROF_*, B04_PC_TRACE,
 * B04_THREAD_STATS, the P52W sampler) forces mode 0 at start-up, so
 * nothing that measures the old counters starts reading zeroes. */
extern int b04_pc_mode;
void b04_set_pc_slow(uint32_t pc);

static B04_ALWAYS_INLINE void b04_set_pc_fast(B04CpuState *cpu, uint32_t pc)
{
    unsigned tid;
    cpu->r_insn_pc = pc;
    if (unlikely(b04_pc_diag_active)) {
        tid = (unsigned)cpu->r_thread_id;
        if (tid < B04_LIVE_MAX) {
            b04_live_pc[tid] = pc;
            ++b04_live_blocks[tid];
        }
        b04_set_pc_slow(pc);
        return;
    }
    if (likely(b04_pc_mode == 1)) {
        tid = (unsigned)cpu->r_thread_id;
        if (tid < B04_LIVE_MAX) b04_live_pc[tid] = pc;
        return;
    }
    if (b04_pc_mode == 0) {
        tid = (unsigned)cpu->r_thread_id;
        if (tid < B04_LIVE_MAX) {
            b04_live_pc[tid] = pc;
            ++b04_live_blocks[tid];
        }
    }
}
void b04_mmx_store(uint32_t address, uint64_t value);
uint64_t b04_mmx_load(uint32_t address);
#define MMX_PXOR(a, b) ((B04Mmx)(a) ^ (B04Mmx)(b))
#define MMX_TO32(v) ((uint32_t)(v))
#define MMX_FROM32(v) ((B04Mmx)(uint32_t)(v))
#define MMX_PAND(a, b) ((B04Mmx)(a) & (B04Mmx)(b))
#define MMX_POR(a, b) ((B04Mmx)(a) | (B04Mmx)(b))
#define MMX_PSLLQ(a, b) ((uint64_t)(b) >= 64u ? (B04Mmx)0u : ((B04Mmx)(a) << (uint64_t)(b)))
static inline B04Mmx b04_mmx_punpcklbw(B04Mmx a, B04Mmx b) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        uint64_t ba = ((uint64_t)a >> (i * 8u)) & 0xFFu;
        uint64_t bb = ((uint64_t)b >> (i * 8u)) & 0xFFu;
        r |= (ba << (i * 16u)) | (bb << (i * 16u + 8u));
    }
    return (B04Mmx)r;
}
static inline B04Mmx b04_mmx_punpckhbw(B04Mmx a, B04Mmx b) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        uint64_t ba = ((uint64_t)a >> ((i + 4u) * 8u)) & 0xFFu;
        uint64_t bb = ((uint64_t)b >> ((i + 4u) * 8u)) & 0xFFu;
        r |= (ba << (i * 16u)) | (bb << (i * 16u + 8u));
    }
    return (B04Mmx)r;
}
static inline B04Mmx b04_mmx_packuswb(B04Mmx a, B04Mmx b) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        int16_t wa = (int16_t)(((uint64_t)a >> (i * 16u)) & 0xFFFFu);
        int16_t wb = (int16_t)(((uint64_t)b >> (i * 16u)) & 0xFFFFu);
        uint64_t ca = (wa < 0) ? 0u : (wa > 255 ? 255u : (uint64_t)wa);
        uint64_t cb = (wb < 0) ? 0u : (wb > 255 ? 255u : (uint64_t)wb);
        r |= (ca << (i * 8u)) | (cb << ((i + 4u) * 8u));
    }
    return (B04Mmx)r;
}
#define MMX_PUNPCKLBW(a, b) b04_mmx_punpcklbw((a), (b))
#define MMX_PUNPCKHBW(a, b) b04_mmx_punpckhbw((a), (b))
#define MMX_PACKUSWB(a, b) b04_mmx_packuswb((a), (b))
static inline B04Mmx b04_mmx_pshufw(B04Mmx a, uint32_t imm) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        unsigned sel = (imm >> (i * 2u)) & 3u;
        uint64_t w = ((uint64_t)a >> (sel * 16u)) & 0xFFFFu;
        r |= w << (i * 16u);
    }
    return (B04Mmx)r;
}
static inline B04Mmx b04_mmx_psubsw(B04Mmx a, B04Mmx b) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        int32_t wa = (int16_t)(((uint64_t)a >> (i * 16u)) & 0xFFFFu);
        int32_t wb = (int16_t)(((uint64_t)b >> (i * 16u)) & 0xFFFFu);
        int32_t d = wa - wb;
        if (d > 32767) d = 32767;
        else if (d < -32768) d = -32768;
        r |= ((uint64_t)(uint16_t)(int16_t)d) << (i * 16u);
    }
    return (B04Mmx)r;
}
static inline B04Mmx b04_mmx_pmullw(B04Mmx a, B04Mmx b) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        int32_t wa = (int16_t)(((uint64_t)a >> (i * 16u)) & 0xFFFFu);
        int32_t wb = (int16_t)(((uint64_t)b >> (i * 16u)) & 0xFFFFu);
        r |= ((uint64_t)(uint16_t)(wa * wb)) << (i * 16u);
    }
    return (B04Mmx)r;
}
static inline B04Mmx b04_mmx_psrlw(B04Mmx a, uint64_t cnt) {
    if (cnt >= 16u) return (B04Mmx)0u;
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        uint16_t wa = (uint16_t)(((uint64_t)a >> (i * 16u)) & 0xFFFFu);
        r |= ((uint64_t)(uint16_t)(wa >> cnt)) << (i * 16u);
    }
    return (B04Mmx)r;
}
static inline B04Mmx b04_mmx_paddb(B04Mmx a, B04Mmx b) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 8u; ++i) {
        uint8_t ba = (uint8_t)(((uint64_t)a >> (i * 8u)) & 0xFFu);
        uint8_t bb = (uint8_t)(((uint64_t)b >> (i * 8u)) & 0xFFu);
        r |= ((uint64_t)(uint8_t)(ba + bb)) << (i * 8u);
    }
    return (B04Mmx)r;
}
static inline B04Mmx b04_mmx_paddusb(B04Mmx a, B04Mmx b) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 8u; ++i) {
        uint32_t ba = (uint32_t)(((uint64_t)a >> (i * 8u)) & 0xFFu);
        uint32_t bb = (uint32_t)(((uint64_t)b >> (i * 8u)) & 0xFFu);
        uint32_t s = ba + bb;
        if (s > 255u) s = 255u;
        r |= ((uint64_t)s) << (i * 8u);
    }
    return (B04Mmx)r;
}
static inline B04Mmx b04_mmx_psubusb(B04Mmx a, B04Mmx b) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 8u; ++i) {
        uint32_t ba = (uint32_t)(((uint64_t)a >> (i * 8u)) & 0xFFu);
        uint32_t bb = (uint32_t)(((uint64_t)b >> (i * 8u)) & 0xFFu);
        uint32_t d = (ba > bb) ? (ba - bb) : 0u;
        r |= ((uint64_t)d) << (i * 8u);
    }
    return (B04Mmx)r;
}
static inline B04Mmx b04_mmx_paddusw(B04Mmx a, B04Mmx b) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        uint32_t wa = (uint32_t)(((uint64_t)a >> (i * 16u)) & 0xFFFFu);
        uint32_t wb = (uint32_t)(((uint64_t)b >> (i * 16u)) & 0xFFFFu);
        uint32_t s = wa + wb;
        if (s > 65535u) s = 65535u;
        r |= ((uint64_t)s) << (i * 16u);
    }
    return (B04Mmx)r;
}
static inline B04Mmx b04_mmx_pcmpgtw(B04Mmx a, B04Mmx b) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        int16_t wa = (int16_t)(((uint64_t)a >> (i * 16u)) & 0xFFFFu);
        int16_t wb = (int16_t)(((uint64_t)b >> (i * 16u)) & 0xFFFFu);
        if (wa > wb) r |= (0xFFFFULL << (i * 16u));
    }
    return (B04Mmx)r;
}
static inline B04Mmx b04_mmx_packsswb(B04Mmx a, B04Mmx b) {
    uint64_t r = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        int16_t wa = (int16_t)(((uint64_t)a >> (i * 16u)) & 0xFFFFu);
        int16_t wb = (int16_t)(((uint64_t)b >> (i * 16u)) & 0xFFFFu);
        int8_t ca = (wa > 127) ? 127 : (wa < -128 ? -128 : (int8_t)wa);
        int8_t cb = (wb > 127) ? 127 : (wb < -128 ? -128 : (int8_t)wb);
        r |= ((uint64_t)(uint8_t)ca << (i * 8u)) | ((uint64_t)(uint8_t)cb << ((i + 4u) * 8u));
    }
    return (B04Mmx)r;
}
#define MMX_PSHUFW(a, imm) b04_mmx_pshufw((a), (uint32_t)(imm))
#define MMX_PSUBSW(a, b) b04_mmx_psubsw((a), (b))
#define MMX_PMULLW(a, b) b04_mmx_pmullw((a), (b))
#define MMX_PSRLW(a, cnt) b04_mmx_psrlw((a), (uint64_t)(cnt))
#define MMX_PADDB(a, b) b04_mmx_paddb((a), (b))
#define MMX_PADDUSB(a, b) b04_mmx_paddusb((a), (b))
#define MMX_PSUBUSB(a, b) b04_mmx_psubusb((a), (b))
#define MMX_PADDUSW(a, b) b04_mmx_paddusw((a), (b))
#define MMX_PCMPGTW(a, b) b04_mmx_pcmpgtw((a), (b))
#define MMX_PACKSSWB(a, b) b04_mmx_packsswb((a), (b))
#define MMX_PUNPCKLWD(a, b) ((((uint64_t)(a) & 0xFFFFu)) | ((((uint64_t)(b) & 0xFFFFu)) << 16) | ((((uint64_t)(a) >> 16) & 0xFFFFu) << 32) | ((((uint64_t)(b) >> 16) & 0xFFFFu) << 48))
#define MMX_PUNPCKHWD(a, b) (((((uint64_t)(a) >> 32) & 0xFFFFu)) | (((((uint64_t)(b) >> 32) & 0xFFFFu)) << 16) | ((((uint64_t)(a) >> 48) & 0xFFFFu) << 32) | ((((uint64_t)(b) >> 48) & 0xFFFFu) << 48))
#define MMX_PUNPCKHDQ(a, b) ((((uint64_t)(a) >> 32) & 0xFFFFFFFFu) | ((((uint64_t)(b) >> 32) & 0xFFFFFFFFu) << 32))
#define MMX_PUNPCKLDQ(a, b) (((B04Mmx)(a) & 0xFFFFFFFFu) | (((B04Mmx)(b) & 0xFFFFFFFFu) << 32))
#define MMX_MEM(address) b04_mmx_load((uint32_t)(address))
#define MMX_STORE(address, value) b04_mmx_store((uint32_t)(address), (uint64_t)(value))
B04Xmm b04_xmm_zero(void);
B04Xmm b04_xmm_load(uint32_t address);
void b04_xmm_store(uint32_t address, const B04Xmm *value);
#define XMM_ZERO() b04_xmm_zero()
#define XMM_LOAD(address) b04_xmm_load((uint32_t)(address))
#define XMM_STORE(address, value) b04_xmm_store((uint32_t)(address), &(value))
uint32_t recomp_pushfd(void);
void recomp_popfd(uint32_t value);
void recomp_cpuid(void);
#define XBOX_PTR(va) ((uintptr_t)b04_mem8_ptr((uint32_t)(va)))
#define RECOMP_DF_STEP(size) (g_df ? -(int32_t)(size) : (int32_t)(size))

#define eax g_eax
#define ecx g_ecx
#define edx g_edx
#define esp g_esp
#define ebx g_ebx
#define esi g_esi
#define edi g_edi

#define MEM8(address)  (*b04_mem8_ptr((uint32_t)(address)))
#define MEM16(address) (*b04_mem16_ptr((uint32_t)(address)))
#define MEM32(address) (*b04_mem32_ptr((uint32_t)(address)))
#define MEM64(address) (*b04_mem64_ptr((uint32_t)(address)))
#define MEMF(address)  (*b04_mem_float_ptr((uint32_t)(address)))
#define MEMD(address)  (*b04_mem_double_ptr((uint32_t)(address)))
#define SMEM8(address) (*(int8_t *)b04_mem8_ptr((uint32_t)(address)))
#define SMEM16(address) (*(int16_t *)b04_mem16_ptr((uint32_t)(address)))
#define SMEM32(address) (*(int32_t *)b04_mem32_ptr((uint32_t)(address)))
#define SMEM64(address) (*(int64_t *)b04_mem64_ptr((uint32_t)(address)))

#define PUSH32(sp, value) b04_push32(&(sp), (uint32_t)(value))
#define POP32(sp, dst)    b04_pop32(&(sp), &(dst))

#define LO8(value)  ((uint32_t)((value) & 0xFFu))
#define HI8(value)  ((uint32_t)(((value) >> 8) & 0xFFu))
#define SX8(value)  ((uint32_t)(int32_t)(int8_t)((value) & 0xFFu))
#define SX16(value) ((uint32_t)(int32_t)(int16_t)((value) & 0xFFFFu))
#define LO16(value) ((uint32_t)((value) & 0xFFFFu))
#define HI16(value) ((uint32_t)(((value) >> 16) & 0xFFFFu))
#define ZX8(value)  ((uint32_t)(uint8_t)(value))
#define ZX16(value) ((uint32_t)(uint16_t)(value))
#define SET_LO8(dst, value)     do { (dst) = ((dst) & 0xFFFFFF00u) | ((uint32_t)(value) & 0xFFu); } while (0)
#define SET_LO16(dst, value)     do { (dst) = ((dst) & 0xFFFF0000u) | ((uint32_t)(value) & 0xFFFFu); } while (0)
#define SET_HI8(dst, value)      do { (dst) = ((dst) & 0xFFFF00FFu) | (((uint32_t)(value) & 0xFFu) << 8); } while (0)
#define SET_HI16(dst, value)     do { (dst) = ((dst) & 0x0000FFFFu) | (((uint32_t)(value) & 0xFFFFu) << 16); } while (0)

#define CMP_EQ(a, b) ((uint32_t)(a) == (uint32_t)(b))
#define CMP_NE(a, b) ((uint32_t)(a) != (uint32_t)(b))
#define CMP_A(a, b)  ((uint32_t)(a) >  (uint32_t)(b))
#define CMP_AE(a, b) ((uint32_t)(a) >= (uint32_t)(b))
#define CMP_B(a, b)  ((uint32_t)(a) <  (uint32_t)(b))
#define CMP_BE(a, b) ((uint32_t)(a) <= (uint32_t)(b))
#define CMP_L(a, b)  ((int32_t)(a) <  (int32_t)(b))
#define CMP_LE(a, b) ((int32_t)(a) <= (int32_t)(b))
#define CMP_G(a, b)  ((int32_t)(a) >  (int32_t)(b))
#define CMP_GE(a, b) ((int32_t)(a) >= (int32_t)(b))

/* Real x86 RET: pop the saved EIP, publish restored EBP, return to the
 * generated caller continuation. */
#define B04_GUEST_RET_AT(ret_va, restored_ebp) \
    do { b04_guest_ret_at((uint32_t)(ret_va), (uint32_t)(restored_ebp), 0u); return; } while (0)
#define B04_GUEST_RET(restored_ebp) \
    do { b04_guest_ret((uint32_t)(restored_ebp), 0u); return; } while (0)
#define B04_GUEST_RET_N(restored_ebp, extra) \
    do { b04_guest_ret((uint32_t)(restored_ebp), (uint32_t)(extra)); return; } while (0)

#define RECOMP_PARITY8(value) b04_parity8((uint32_t)(value))
#define B04_UNTRANSLATED_BRANCH(target) \
    do { b04_untranslated_branch((uint32_t)(target)); } while (0)
#define B04_UNTRANSLATED_CALL(target) b04_untranslated_call((uint32_t)(target))
#define B04_UNSUPPORTED_CRT_CALL(target, site) \
    do { b04_unsupported_crt_call((uint32_t)(target), (uint32_t)(site)); } while (0)

/* Bounded diagnostics only. The regular generated translation unit has
 * no extra calls, locals, branches or hand-maintained duplicate macros. */
#ifdef B04_T14_COST
unsigned b04_t14_cost_enter(unsigned tid,uint32_t target,uint32_t caller,unsigned kind);
void b04_t14_cost_leave(unsigned tid,unsigned token);
#define B04_T14_OPEN(address,caller,kind) unsigned _b04_cost_tid=(unsigned)b04_thread_id; \
    unsigned _b04_cost_token=b04_t14_cost_enter(_b04_cost_tid,(address),(caller),(kind))
#define B04_T14_CLOSE() b04_t14_cost_leave(_b04_cost_tid,_b04_cost_token)
#else
#define B04_T14_OPEN(address,caller,kind)
#define B04_T14_CLOSE()
#endif
#ifndef __SWITCH__
extern int b04_t29_trace_active;
void b04_t29_trace_abi(uint32_t addr);
void b04_t29_trace_icall(uint32_t site);
#define B04_T29_TRACE_ABI_CALL(address) \
    do { if (b04_t29_trace_active) b04_t29_trace_abi((uint32_t)(address)); } while (0)
#define B04_T29_TRACE_ICALL(site) \
    do { if (b04_t29_trace_active) b04_t29_trace_icall((uint32_t)(site)); } while (0)
#else
#define B04_T29_TRACE_ABI_CALL(address) ((void)0)
#define B04_T29_TRACE_ICALL(site) ((void)0)
#endif
/* Optional Stage 27 direct-call attribution. All call targets below
 * are translation-time constants. Regular builds add no instrumentation. */
#if defined(__SWITCH__) && defined(B04_S27_PROBE)
unsigned b04_s27_direct(uint32_t address);
void b04_s27_finish(unsigned depth);
#define B04_S27_TRACK(a) ((a)==0x47af90u || (a)==0x47b270u || (a)==0x447150u || \
                          (a)==0x44a1d0u || (a)==0x4487f0u || (a)==0x44c6f0u || (a)==0x44cb80u)
#define B04_S27_OPEN(a) unsigned _s27_depth=B04_S27_TRACK(a)?b04_s27_direct(a):0u
#define B04_S27_CLOSE() do { if (_s27_depth) b04_s27_finish(_s27_depth); } while (0)
#else
#define B04_S27_OPEN(a) ((void)0)
#define B04_S27_CLOSE() ((void)0)
#endif
#define RECOMP_ABI_CALL(address, function) \
    do { \
        uint32_t _b04_prev_expected = g_expected_ret; \
        int _b04_ar54_skip = 0; \
        if ((uint32_t)(address) == 0x00438820u) \
            _b04_ar54_skip = b04_t39_ar52_texture_load_try(); \
        if (!_b04_ar54_skip) { \
            b04_t08_call_enter(&g_expected_ret, g_esp, (unsigned)b04_thread_id, (uint32_t)(address)); \
            B04_T29_TRACE_ABI_CALL(address); \
            B04_S27_OPEN(address); \
            (void)(address); \
            B04_T14_OPEN((uint32_t)(address),g_expected_ret,1u); \
            (function)(); \
            B04_T14_CLOSE(); \
            B04_S27_CLOSE(); \
        } \
        g_expected_ret = _b04_prev_expected; \
        if (!_b04_ar54_skip && g_pc != 0u) { return; } \
    } while (0)
#define RECOMP_ITAIL(target) b04_untranslated_branch((uint32_t)(target))
#define RECOMP_ICALL_SAFE_AT(target, saved_esp, site) \
    do { \
        B04_T29_TRACE_ICALL(site); \
        b04_platform_icall((uint32_t)(target), (uint32_t)(saved_esp), (uint32_t)(site)); \
    } while (0)
#define RECOMP_ICALL_SAFE(target, saved_esp) \
    b04_platform_icall((uint32_t)(target), (uint32_t)(saved_esp), 0u)
#define RECOMP_ICALL_GUARD_HIT()  ((void)0)
#define RECOMP_ICALL_GUARD_MISS() ((void)0)
#define B04_NOTE_PC(pc, what) b04_note_pc((uint32_t)(pc), (what))
#define B04_WORKER_CTX_CAPTURE(ptr, which)     b04_worker_ctx_capture((uint32_t)(ptr), (unsigned)(which))
#define B04_STACK_TRACE(tag_pc) b04_stack_trace((uint32_t)(tag_pc))
#define B04_FP_CAPTURE(tag_pc) b04_fp_capture((uint32_t)(tag_pc))

/* x87/SSE guest-state helpers used by the pinned lifter's FPU lifts. */
double b04_fp_round_precision(double value, uint16_t cw);
double b04_fp_round_integer(double value, uint16_t cw);
int b04_fp_compare(double a, double b);
uint16_t b04_fp_compare_cc(int cmp);
int64_t b04_fist(double value, uint16_t cw, int bits);
double b04_frndint(double value, uint16_t cw);
uint16_t b04_fxam(double value);
#define RECOMP_FP_PC(v) b04_fp_round_precision((v), g_fp_control_word)
#define RECOMP_FCMP(a, b) b04_fp_compare((a), (b))
#define RECOMP_FCMP_CC(c) b04_fp_compare_cc((c))
#define recomp_fist(v, cw, bits) b04_fist((v), (cw), (bits))
#define recomp_frndint(v, cw) b04_frndint((v), (cw))
#define recomp_fxam(v) b04_fxam((v))

/* XBOX_FS_BASE is the bounded TEB emulation VA; B04_TEB_BASE comes from the
 * generated layout header, which is included after this one. */
#define XBOX_FS_BASE B04_TEB_BASE

int b04_dispatch_pc(uint32_t pc);
int b04_message_selftest(void);
/* PLANB-52 Step 3: SetTimer / KillTimer / WM_TIMER synthesis self-test.  Both
 * hosts print the same WM_TIMER_SELFTEST line at boot. */
int b04_wm_timer_selftest(void);
/* PLANB-53 A1: the guest indirect-call fast path asks "is this call site one of
 * the PE import call sites?"; this proves the O(1) index answer equals the
 * linear scan over all b04_import_binding_count records.  Printed on both
 * hosts as BINDING_INDEX_SELFTEST ... ok=1. */
int b04_binding_index_selftest(void);
/* PLANB-52 Step 3: windowed per-function block sampler.  b04_p52w_flush_text()
 * must run on a host thread: it forwards a finished window to the console
 * evidence file, and SD writes from a guest thread deadlock the engine. */
void b04_p52w_flush_text(void);
void b04_message_probe(void);
void b04_post_quit_message(uint32_t code);
void b04_post_quit_message_main(uint32_t code);
void b04_debug_regs(const char *what, uint32_t a, uint32_t b, uint32_t c);
/* PLANB T28 config lexical scan fast paths (default OFF). */
int b04_t28_cfg_enabled(void);
int b04_t28_cfg_block_fast(void);
int b04_t28_cfg_tokens_fast(void);
void b04_t28_config_report(void);
/* PLANB T29-C native config apply fast path (default OFF). */
int b04_t29_cfg_enabled(void);
int b04_t29_cfg_apply_fast(void);
void b04_t29_config_report(void);
int b04_t29_config_selftest(void);
/* PLANB T28 async image preparation (default OFF). */
int b04_t28_async_enabled(void);
int b04_t28_async_try_take(const uint8_t *src, unsigned n, uint8_t **out,
                           unsigned *w, unsigned *h, unsigned *fmt);
int b04_t28_async_submit(const uint8_t *src, unsigned n, uint8_t *pix,
                         unsigned w, unsigned h, unsigned fmt, uint64_t decode_us);
void b04_t28_async_cancel(const char *reason);
void b04_t28_async_shutdown(void);
void b04_t28_async_report(void);

#endif
#ifndef B04_RC_ROT_DEFINED
#define B04_RC_ROT_DEFINED
static inline uint32_t b04_rc_rot32(uint32_t v, unsigned n, uint32_t *cf, int left)
{
    n &= 31u;
    for (unsigned i = 0; i < n; ++i) {
        if (left) {
            uint32_t carry = (v >> 31) & 1u;
            v = (v << 1) | (*cf & 1u);
            *cf = carry;
        } else {
            uint32_t carry = v & 1u;
            v = (v >> 1) | ((*cf & 1u) << 31);
            *cf = carry;
        }
    }
    return v;
}
#define RC_ROT(v, n, cf, width, left) b04_rc_rot32((uint32_t)(v), (unsigned)(n), (cf), (int)(left))
#endif
