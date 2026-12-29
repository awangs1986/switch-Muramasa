/* Local Win64 differential harness for PLANB T30-A.
 * Compiles the actual transformed b04_render_48A300 reference and opt bodies
 * against the real inline b04_mem_ptr/b04_t30a_ptr declarations, with a small
 * deterministic guest-memory model and full CPU/memory/error snapshots. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <setjmp.h>
#include <windows.h>
#define B04_CPU_LOCAL_CACHE 1
#include "b04_probe.h"
#include "host/t30a.h"
/* The helper lives in b04_probe.c without B04_CPU_LOCAL_CACHE; the extracted
 * lifted bodies live in generated/startup_lifted.c with the pinned local. */
#undef B04_CPU
#define B04_CPU (&g_b04_cpu)

/* --- minimal runtime globals needed by the extracted lifted bodies --- */
B04_TLS B04CpuState g_b04_cpu;
volatile uint32_t b04_live_pc[B04_LIVE_MAX];
volatile uint64_t b04_live_blocks[B04_LIVE_MAX];
int b04_pc_diag_active;
int b04_pc_mode = 0;
void b04_set_pc_slow(uint32_t pc) { (void)pc; }
unsigned b04_t08_flags;
void b04_t08_enter(unsigned id) { (void)id; }
void b04_t08_leave(unsigned id) { (void)id; }

unsigned b04_t13_mode;
T13Span b04_t13_stack(unsigned tid) { T13Span s = {0, 0, NULL}; (void)tid; return s; }
uint8_t *b04_t13_generic(uint32_t va, unsigned width) { return b04_mem_ptr(va, width); }
void b04_t13_observe(uint32_t va, unsigned width, uint8_t *p) { (void)va; (void)width; (void)p; }
int b04_t13_edge(uint32_t *bp) { (void)bp; return 0; }
void b04_t13_edge_end(uint32_t bp) { (void)bp; }

GuestHeapAlloc heap_allocs[8];
uint16_t b04_heap_page_owner[256];
uint16_t b04_heap_page_owner2[256];
uint32_t b04_fast_heap_base = 0x71000000u;
uint32_t b04_fast_heap_pages = 256u;
const uint8_t *b04_fast_image_data;
uint32_t b04_fast_image_base;
uint32_t b04_fast_image_window;
int b04_mem_bookkeeping;
int b04_verify_mem;

static int watch_active;
static int startupinfo_watch_active;
static int obj_watch_on;
static B04_TLS int b04_slot_on;

static jmp_buf g_jmp;
static int g_error;
static uint32_t g_error_addr;
static unsigned long g_cold_calls;
static unsigned long g_book_events;
static unsigned long g_watch_events;
static int g_sw_evidence_lines;
static int g_cov_opt_ran, g_cov_error, g_cov_changed, g_cov_multirow;

void b04_sw_evidence(const char *text)
{
    (void)text;
    ++g_sw_evidence_lines;
}

static GuestHeapAlloc *find_alloc_by_guest(uint32_t address, size_t width)
{
    unsigned i;
    if (width == 0u) width = 1u;
    for (i = 0; i < 8u; ++i) {
        GuestHeapAlloc *a = &heap_allocs[i];
        if (!a->used || !a->active || !a->native_ptr) continue;
        if (width <= a->guest_size && address >= a->guest_va &&
            address - a->guest_va <= a->guest_size - (uint32_t)width)
            return a;
    }
    return NULL;
}

static uint32_t atomic_add_local(volatile uint32_t *p, uint32_t v)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedExchangeAdd((volatile LONG *)p, (LONG)v);
#else
    return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}
#define b04_p2_atomic_add atomic_add_local
#include "host/t30a.inc"

static void record_access(uint32_t address, size_t width)
{
    (void)address; (void)width;
    if (b04_mem_bookkeeping) ++g_book_events;
    if (watch_active || startupinfo_watch_active) ++g_watch_events;
}

static uint8_t *test_slow(uint32_t address, size_t width)
{
    GuestHeapAlloc *a;
    ++g_cold_calls;
    record_access(address, width);
    a = find_alloc_by_guest(address, width);
    if (a != NULL) return (uint8_t *)a->native_ptr + (address - a->guest_va);
    g_error = 1;
    g_error_addr = address;
    longjmp(g_jmp, 1);
    return NULL;
}

uint8_t *b04_mem_slow(uint32_t address, size_t width) { return test_slow(address, width); }
uint8_t *b04_mem_ptr_cold(uint32_t address, size_t width) { return test_slow(address, width); }
uint8_t *b04_mem_heap_tail(uint32_t address, size_t width, GuestHeapAlloc *a)
{
    ++g_cold_calls;
    record_access(address, width);
    return (uint8_t *)a->native_ptr + (address - a->guest_va);
}
void b04_mem_verify(uint32_t address, size_t width, GuestHeapAlloc *fast)
{ (void)address; (void)width; (void)fast; }

uint32_t b04_read32(uint32_t address) { return *b04_mem32_ptr(address); }
void b04_write32(uint32_t address, uint32_t value) { *b04_mem32_ptr(address) = value; }
void b04_push32(uint32_t *sp, uint32_t value)
{
    uint32_t next = *sp - 4u;
    *b04_mem32_ptr(next) = value;
    *sp = next;
}
void b04_pop32(uint32_t *sp, uint32_t *dst)
{
    *dst = *b04_mem32_ptr(*sp);
    *sp += 4u;
}

#undef B04_CPU
#define B04_CPU b04_cpu_local
#include "t30a_funcs.inc"
#undef B04_CPU
#define B04_CPU (&g_b04_cpu)

/* --- deterministic guest mappings --- */
#define STACK_VA 0x71080000u
#define STACK_SIZE 0x40000u
#define TABLE_VA 0x71010000u
#define TABLE_SIZE 0x4000u
#define IMAGE_BASE 0x50000000u
#define IMAGE_SIZE 0x1000u
static uint8_t stack_mem[STACK_SIZE];
static uint8_t table_mem[TABLE_SIZE];
static uint8_t base_stack[STACK_SIZE];
static uint8_t base_table[TABLE_SIZE];
static uint8_t image_mem[IMAGE_SIZE];
#define TEB_VA 0x7FFDE000u
static uint8_t teb_mem[0x1000];
static int g_slow_pages;
static int g_watch_mode;
static int g_book_mode;

static void map_alloc(unsigned idx, uint32_t va, uint32_t size, uint8_t *buf)
{
    GuestHeapAlloc *a = &heap_allocs[idx];
    unsigned p0 = (va - b04_fast_heap_base) >> 12;
    unsigned pages = (size + 0xfffu) >> 12;
    unsigned p;
    memset(a, 0, sizeof(*a));
    a->used = 1; a->active = 1; a->token = 0x1000u + idx;
    a->guest_va = va; a->guest_size = size; a->requested_size = size;
    a->native_ptr = buf; a->zeroed = 1;
    for (p = 0; p < pages; ++p) {
        unsigned pi = p0 + p;
        if (pi >= 256u) break;
        if (b04_heap_page_owner[pi] == 0u) b04_heap_page_owner[pi] = (uint16_t)(idx + 1u);
        else b04_heap_page_owner[pi] = B04_HEAP_PAGE_SLOW;
    }
}
static void mark_slow_pages(uint32_t va, uint32_t size)
{
    unsigned p0 = (va - b04_fast_heap_base) >> 12;
    unsigned pages = (size + 0xfffu) >> 12;
    unsigned p;
    for (p = 0; p < pages; ++p)
        if (p0 + p < 256u) b04_heap_page_owner[p0 + p] = B04_HEAP_PAGE_SLOW;
}
static void reset_maps(void)
{
    memset(heap_allocs, 0, sizeof(heap_allocs));
    memset(b04_heap_page_owner, 0, sizeof(b04_heap_page_owner));
    memset(b04_heap_page_owner2, 0, sizeof(b04_heap_page_owner2));
    map_alloc(0, STACK_VA, STACK_SIZE, stack_mem);
    map_alloc(1, TABLE_VA, TABLE_SIZE, table_mem);
    map_alloc(2, TEB_VA, 0x1000u, teb_mem);
    if (g_slow_pages) {
        mark_slow_pages(STACK_VA, STACK_SIZE);
        mark_slow_pages(TABLE_VA, TABLE_SIZE);
    }
    b04_fast_image_data = image_mem;
    b04_fast_image_base = IMAGE_BASE;
    b04_fast_image_window = IMAGE_SIZE;
}

typedef struct {
    uint32_t entry_esp, arg1_table, arg2_clip, arg3_start, arg4_y1;
    uint32_t arg5_end, arg6_z1, arg7_a, arg8_b;
    uint32_t init_ecx, init_eax, init_ebp;
    uint32_t tid;
} CaseParams;

static uint32_t rng_state = 0x30A5EEDu;
static uint32_t rnd(void)
{
    uint32_t x = rng_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    rng_state = x;
    return x;
}
static int rnd_range(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

static void init_cpu_before(CaseParams *p, B04CpuState *cpu)
{
    memset(cpu, 0, sizeof(*cpu));
    cpu->r_eflags = 0x202u;
    cpu->r_esp = p->entry_esp;
    cpu->r_ebp = p->init_ebp;
    cpu->r_seh_ebp = p->init_ebp;
    cpu->r_eax = p->init_eax;
    cpu->r_ecx = p->init_ecx;
    cpu->r_edx = 0x12345678u;
    cpu->r_ebx = 0x22222222u;
    cpu->r_esi = 0x33333333u;
    cpu->r_edi = 0x44444444u;
    cpu->r_thread_id = (int)p->tid;
    cpu->r_mxcsr = 0x1F80u;
    cpu->r_fp_control_word = 0x027Fu;
}

static void setup_case(CaseParams *p)
{
    uint32_t *s;
    if (p->entry_esp < STACK_VA + 0x04u ||
        p->entry_esp - STACK_VA > STACK_SIZE - 0x28u) return;
    s = (uint32_t *)(void *)(stack_mem + (p->entry_esp - STACK_VA));
    s[0] = 0x0048A1FFu;
    s[1] = p->arg1_table;
    s[2] = p->arg2_clip;
    s[3] = p->arg3_start;
    s[4] = p->arg4_y1;
    s[5] = p->arg5_end;
    s[6] = p->arg6_z1;
    s[7] = p->arg7_a;
    s[8] = p->arg8_b;
}

typedef struct {
    B04CpuState cpu;
    int error;
    uint32_t error_addr;
    uint64_t blocks;
    uint32_t live_pc;
    unsigned long book_events, watch_events;
    uint64_t mem_hash;
} Snap;

static uint64_t fnv1a64(uint64_t h, const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static void reset_runtime_state(void)
{
    memset(&g_b04_cpu, 0, sizeof(g_b04_cpu));
    memset((void *)b04_live_pc, 0, sizeof(b04_live_pc));
    memset((void *)b04_live_blocks, 0, sizeof(b04_live_blocks));
    b04_mem_bookkeeping = 0;
    b04_pc_diag_active = 0;
    b04_pc_mode = 0;
    watch_active = 0; startupinfo_watch_active = 0; obj_watch_on = 0; b04_slot_on = 0;
    b04_t13_mode = 0;
    g_error = 0; g_error_addr = 0; g_cold_calls = 0; g_book_events = 0; g_watch_events = 0;
    g_sw_evidence_lines = 0;
    memset(t30a_slots, 0, sizeof(t30a_slots));
    t30a_takes = 0; t30a_declines = 0; t30a_registered = 0;
    b04_t30a_on = 0;
}

static void wake_after_error(Snap *sn, CaseParams *p)
{
    sn->cpu = g_b04_cpu;
    sn->error = g_error;
    sn->error_addr = g_error_addr;
    sn->blocks = b04_live_blocks[p->tid < B04_LIVE_MAX ? p->tid : 0];
    sn->live_pc = b04_live_pc[p->tid < B04_LIVE_MAX ? p->tid : 0];
    sn->book_events = g_book_events;
    sn->watch_events = g_watch_events;
    sn->mem_hash = 1469598103934665603ull;
    sn->mem_hash = fnv1a64(sn->mem_hash, stack_mem, sizeof(stack_mem));
    sn->mem_hash = fnv1a64(sn->mem_hash, table_mem, sizeof(table_mem));
    sn->mem_hash = fnv1a64(sn->mem_hash, image_mem, sizeof(image_mem));
}

/* Run one side from the prepared base_stack/base_table template. */
static void run_side(CaseParams *p, int t30a_on, int bookkeeping, Snap *sn)
{
    B04CpuState init;
    reset_runtime_state();
    reset_maps();
    memcpy(stack_mem, base_stack, sizeof(stack_mem));
    memcpy(table_mem, base_table, sizeof(table_mem));
    if (bookkeeping) b04_mem_bookkeeping = 1;
    if (g_watch_mode == 1) watch_active = 1;
    if (g_watch_mode == 2) startupinfo_watch_active = 1;
    b04_t30a_on = 1;
    if (p->tid == 2u) b04_t30a_stack_register(p->tid, STACK_VA, STACK_SIZE);
    if (!t30a_on) b04_t30a_on = 0;
    init_cpu_before(p, &init);
    g_b04_cpu = init;
    setup_case(p);
    if (setjmp(g_jmp) == 0) b04_render_48A300();
    wake_after_error(sn, p);
}

static int snap_equal(const Snap *a, const Snap *b, int check_events)
{
    if (memcmp(&a->cpu, &b->cpu, sizeof(B04CpuState)) != 0) return 0;
    if (a->error != b->error || a->error_addr != b->error_addr) return 0;
    if (a->blocks != b->blocks || a->live_pc != b->live_pc) return 0;
    if (a->mem_hash != b->mem_hash) return 0;
    if (check_events && (a->book_events != b->book_events || a->watch_events != b->watch_events)) return 0;
    return 1;
}

static int run_pair(CaseParams *p, const char *name, int check_events)
{
    Snap ref, opt;
    run_side(p, 0, 0, &ref);
    run_side(p, 1, 0, &opt);
    if (!snap_equal(&ref, &opt, check_events)) {
        fprintf(stderr, "T30A_DIFF_FAIL %s err=%d/%d addr=%08x/%08x blocks=%llu/%llu pc=%08x/%08x\n",
                name, ref.error, opt.error, ref.error_addr, opt.error_addr,
                (unsigned long long)ref.blocks, (unsigned long long)opt.blocks,
                ref.live_pc, opt.live_pc);
        return 0;
    }
    return 1;
}

static int run_direct_ptr_checks(void)
{
    T30ASpan sp;
    uint8_t *p1, *p2;
    unsigned long before;
    int caught = 0;
    reset_runtime_state();
    g_slow_pages = 1;
    reset_maps();
    b04_t30a_on = 1;
    b04_t30a_stack_register(2, STACK_VA, STACK_SIZE);
    b04_thread_id = 2;
    sp = b04_t30a_stack_span();
    if (sp.base == NULL || sp.bytes != STACK_SIZE) return 0;
    /* CRT reserves padding. Only the requested stack may enter the fast span.
     * Metadata-only checks, no padded byte is accessed in this fixture. */
    heap_allocs[0].guest_size = STACK_SIZE + 64u;
    b04_t30a_stack_register(2, STACK_VA, STACK_SIZE);
    sp = b04_t30a_stack_span();
    if (sp.base != stack_mem || sp.bytes != STACK_SIZE) return 0;
    heap_allocs[0].requested_size = STACK_SIZE - 4u;
    b04_t30a_stack_register(2, STACK_VA, STACK_SIZE);
    if (b04_t30a_stack_span().base != NULL) return 0;
    heap_allocs[0].requested_size = STACK_SIZE;
    heap_allocs[0].guest_size = STACK_SIZE - 4u;
    b04_t30a_stack_register(2, STACK_VA, STACK_SIZE);
    if (b04_t30a_stack_span().base != NULL) return 0;
    heap_allocs[0].guest_size = STACK_SIZE;
    b04_t30a_stack_register(2, STACK_VA, STACK_SIZE);
    sp = b04_t30a_stack_span();
    g_b04_cpu.r_esp = STACK_VA + 0x30000u;
    before = g_cold_calls;
    p1 = b04_t30a_ptr(sp, g_b04_cpu.r_esp + 0x10u, 4u);
    if (p1 != stack_mem + 0x30010u || g_cold_calls != before) return 0;
    before = g_cold_calls;
    if (b04_t30a_ptr(sp, IMAGE_BASE + 4u, 4u) != image_mem + 4u) return 0;
    if (g_cold_calls != before) return 0;
    /* simulated TEB/TLS mapping must go through the original resolver */
    before = g_cold_calls;
    if (b04_t30a_ptr(sp, TEB_VA + 8u, 4u) != teb_mem + 8u) return 0;
    if (g_cold_calls <= before) return 0;
    before = g_cold_calls;
    p1 = b04_t30a_ptr(sp, STACK_VA + 0x30002u, 4u);
    if (g_cold_calls <= before) return 0;
    (void)p1;
    before = g_cold_calls;
    if (setjmp(g_jmp) == 0) {
        p2 = b04_t30a_ptr(sp, STACK_VA + STACK_SIZE - 2u, 4u);
        (void)p2;
    } else caught = 1;
    if (!caught || g_cold_calls <= before) return 0;
    b04_mem_bookkeeping = 1;
    before = g_book_events;
    p1 = b04_t30a_ptr(sp, STACK_VA + 0x30000u, 4u);
    if (g_book_events != before + 1u) return 0;
    b04_mem_bookkeeping = 0;
    g_slow_pages = 0;
    return 1;
}

static void zero_templates(void)
{
    memset(base_stack, 0, sizeof(base_stack));
    memset(base_table, 0, sizeof(base_table));
    memset(image_mem, 0, sizeof(image_mem));
}

static int run_boundary_cases(void)
{
    CaseParams p;
    int ok = 1;
    memset(&p, 0, sizeof(p));
    p.tid = 2; p.entry_esp = STACK_VA + 0x30000u;
    p.arg1_table = TABLE_VA; p.arg2_clip = 8; p.arg3_start = 0; p.arg5_end = 8;
    p.arg4_y1 = 20; p.arg6_z1 = -10; p.arg7_a = 7; p.arg8_b = -5;
    p.init_ecx = 3; p.init_eax = -2; p.init_ebp = 0x7000;
    g_slow_pages = 0;
    zero_templates();
    /* empty/no-op range: start >= end */
    p.arg3_start = 3; p.arg5_end = 3;
    if (!run_pair(&p, "empty-range", 0)) ok = 0;
    /* clip smaller than end */
    p.arg3_start = 0; p.arg5_end = 8; p.arg2_clip = 3;
    if (!run_pair(&p, "clip-smaller", 0)) ok = 0;
    /* start at clip */
    p.arg3_start = 3; p.arg5_end = 8; p.arg2_clip = 3;
    if (!run_pair(&p, "start-at-clip", 0)) ok = 0;
    /* end at clip */
    p.arg3_start = 0; p.arg5_end = 8; p.arg2_clip = 8;
    if (!run_pair(&p, "end-at-clip", 0)) ok = 0;
    /* table inside the stack allocation: alias between translated stack
       operands and raw table writes */
    p.arg1_table = STACK_VA + 0x10000u;
    p.arg3_start = 0; p.arg5_end = 8; p.arg2_clip = 8;
    {
        CaseParams pa = p;
        Snap ref, opt;
        run_side(&pa, 0, 0, &ref);
        run_side(&pa, 1, 0, &opt);
        if (!snap_equal(&ref, &opt, 0)) { fprintf(stderr, "T30A_BOUNDARY_FAIL alias\n"); ok = 0; }
    }
    /* table overlapping the active stack frame */
    p.arg1_table = STACK_VA + 0x30000u - 0x40u;
    {
        Snap ref, opt;
        run_side(&p, 0, 0, &ref);
        run_side(&p, 1, 0, &opt);
        if (!snap_equal(&ref, &opt, 0)) { fprintf(stderr, "T30A_BOUNDARY_FAIL active-alias\n"); ok = 0; }
    }
    /* unaligned guest esp: t30a must decline and original must run */
    p.arg1_table = TABLE_VA; p.arg3_start = 0; p.arg5_end = 8; p.arg2_clip = 8;
    p.entry_esp = STACK_VA + 0x30004u;
    {
        Snap ref, opt;
        run_side(&p, 0, 0, &ref);
        run_side(&p, 1, 0, &opt);
        if (!snap_equal(&ref, &opt, 0) || t30a_takes != 0) {
            fprintf(stderr, "T30A_BOUNDARY_FAIL unaligned-esp takes=%u\n", t30a_takes);
            ok = 0;
        }
    }
    /* esp near stack end: margin guard must decline */
    p.entry_esp = STACK_VA + STACK_SIZE - 0x40u;
    {
        Snap ref, opt;
        run_side(&p, 0, 0, &ref);
        run_side(&p, 1, 0, &opt);
        if (!snap_equal(&ref, &opt, 0) || t30a_takes != 0) {
            fprintf(stderr, "T30A_BOUNDARY_FAIL stack-margin takes=%u\n", t30a_takes);
            ok = 0;
        }
    }
    /* esp outside stack: t30a declines; both fail identically */
    p.entry_esp = STACK_VA - 0x100u;
    {
        Snap ref, opt;
        run_side(&p, 0, 0, &ref);
        run_side(&p, 1, 0, &opt);
        if (!snap_equal(&ref, &opt, 0) || t30a_takes != 0 || !ref.error) {
            fprintf(stderr, "T30A_BOUNDARY_FAIL stack-outside takes=%u err=%d\n",
                    t30a_takes, ref.error);
            ok = 0;
        }
    }
    /* watch/bookkeeping active: opt declines and records same events */
    p.entry_esp = STACK_VA + 0x30000u;
    p.arg1_table = TABLE_VA; p.arg3_start = 0; p.arg5_end = 8; p.arg2_clip = 8;
    {
        Snap ref, opt;
        run_side(&p, 0, 1, &ref);
        run_side(&p, 1, 1, &opt);
        if (!snap_equal(&ref, &opt, 1) || t30a_takes != 0 || opt.book_events == 0) {
            fprintf(stderr, "T30A_BOUNDARY_FAIL bookkeeping takes=%u events=%lu/%lu\n",
                    t30a_takes, ref.book_events, opt.book_events);
            ok = 0;
        }
    }
    /* armed watch windows: opt declines and both sides observe same reads */
    {
        int wm;
        g_slow_pages = 1;
        for (wm = 1; wm <= 2; ++wm) {
            Snap ref, opt;
            g_watch_mode = wm;
            run_side(&p, 0, 0, &ref);
            run_side(&p, 1, 0, &opt);
            g_watch_mode = 0;
            if (!snap_equal(&ref, &opt, 1) || t30a_takes != 0 || opt.watch_events == 0) {
                fprintf(stderr, "T30A_BOUNDARY_FAIL watch-mode=%d takes=%u events=%lu/%lu\n",
                        wm, t30a_takes, ref.watch_events, opt.watch_events);
                ok = 0;
            }
        }
        g_slow_pages = 0;
    }
    /* invalid table pointer: both must report the same fault */
    p.arg1_table = 0xDEADBEEFu;
    {
        Snap ref, opt;
        run_side(&p, 0, 0, &ref);
        run_side(&p, 1, 0, &opt);
        if (!snap_equal(&ref, &opt, 0) || !ref.error) {
            fprintf(stderr, "T30A_BOUNDARY_FAIL invalid-table err=%d/%d\n", ref.error, opt.error);
            ok = 0;
        }
    }
    /* table end crossing: rows cross the allocation boundary */
    p.arg1_table = TABLE_VA + TABLE_SIZE - 20u * 2u - 4u;
    p.arg3_start = 0; p.arg5_end = 4; p.arg2_clip = 4;
    {
        Snap ref, opt;
        run_side(&p, 0, 0, &ref);
        run_side(&p, 1, 0, &opt);
        if (!snap_equal(&ref, &opt, 0)) { fprintf(stderr, "T30A_BOUNDARY_FAIL table-cross\n"); ok = 0; }
    }
    /* shared-page cold resolution path with SLOW pages */
    p.arg1_table = TABLE_VA; p.entry_esp = STACK_VA + 0x30000u;
    p.arg3_start = 0; p.arg5_end = 8; p.arg2_clip = 8;
    {
        Snap ref, opt;
        g_slow_pages = 1;
        run_side(&p, 0, 0, &ref);
        run_side(&p, 1, 0, &opt);
        g_slow_pages = 0;
        if (!snap_equal(&ref, &opt, 0)) {
            fprintf(stderr, "T30A_BOUNDARY_FAIL slow-pages\n");
            ok = 0;
        }
    }
    return ok;
}

static int run_cost(int reps, int slow_pages)
{
    CaseParams p;
    uint64_t best[2] = {UINT64_MAX, UINT64_MAX};
    int side, r;
    int ok = 1;
    const int row_count = 12;
    memset(&p, 0, sizeof(p));
    p.tid = 2; p.entry_esp = STACK_VA + 0x30000u;
    p.arg1_table = TABLE_VA; p.arg2_clip = 12; p.arg3_start = 0; p.arg5_end = 12;
    p.arg4_y1 = 20; p.arg6_z1 = -10; p.arg7_a = 7; p.arg8_b = -5;
    p.init_ecx = 3; p.init_eax = -2; p.init_ebp = 0x7000;
    zero_templates();
    {
        int j;
        for (j = 0; j < row_count; ++j) {
            uint8_t *row = base_table + (size_t)j * 20u;
            int16_t left = (int16_t)(-40 + j * 3);
            int16_t right = (int16_t)(20 + j * 3);
            uint32_t a = 0x100u + (uint32_t)j, b = 0x200u - (uint32_t)j;
            memcpy(row + 0, &left, 2); memcpy(row + 2, &right, 2);
            memcpy(row + 4, &a, 4); memcpy(row + 8, &b, 4);
            memcpy(row + 12, &a, 4); memcpy(row + 16, &b, 4);
        }
    }
    g_slow_pages = slow_pages;
    reset_maps();
    for (side = 0; side < 2; ++side) {
        for (r = 0; r < 5; ++r) {
            LARGE_INTEGER f, t0, t1;
            B04CpuState init;
            int i;
            reset_runtime_state();
            reset_maps();
            memcpy(stack_mem, base_stack, sizeof(stack_mem));
            memcpy(table_mem, base_table, sizeof(table_mem));
            b04_t30a_on = 1;
            b04_t30a_stack_register(2, STACK_VA, STACK_SIZE);
            if (!side) b04_t30a_on = 0;
            init_cpu_before(&p, &init);
            QueryPerformanceFrequency(&f);
            QueryPerformanceCounter(&t0);
            for (i = 0; i < reps; ++i) {
                memcpy(table_mem, base_table, (size_t)row_count * 20u);
                g_b04_cpu = init;
                setup_case(&p);
                if (setjmp(g_jmp) == 0) b04_render_48A300();
                if (g_error) { ok = 0; break; }
            }
            QueryPerformanceCounter(&t1);
            {
                uint64_t dt = (uint64_t)(t1.QuadPart - t0.QuadPart);
                if (dt < best[side]) best[side] = dt;
            }
        }
    }
    {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        printf("T30A_COST slow_pages=%d reps=%d ref_ticks=%llu opt_ticks=%llu ref_ms=%.3f opt_ms=%.3f ref_ns_per=%llu opt_ns_per=%llu\n",
               slow_pages, reps,
               (unsigned long long)best[0], (unsigned long long)best[1],
               (double)best[0] * 1000.0 / (double)f.QuadPart,
               (double)best[1] * 1000.0 / (double)f.QuadPart,
               (unsigned long long)(best[0] * 1000000000ull / ((uint64_t)f.QuadPart * (uint64_t)reps)),
               (unsigned long long)(best[1] * 1000000000ull / ((uint64_t)f.QuadPart * (uint64_t)reps)));
    }
    g_slow_pages = 0;
    return ok;
}

int main(void)
{
    int pass = 1;
    int i;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    printf("T30A_DIFF begin\n");
    {
        int sw_ok;
        _putenv_s("B04_T30A", "");
        b04_t30a_init();
        sw_ok = (b04_t30a_on == 0);
        _putenv_s("B04_T30A", "on");
        b04_t30a_init();
        sw_ok = sw_ok && (b04_t30a_on == 1);
        _putenv_s("B04_T30A", "off");
        b04_t30a_init();
        sw_ok = sw_ok && (b04_t30a_on == 0);
        _putenv_s("B04_T30A", "");
        b04_t30a_init();
        printf("T30A_SWITCH ok=%d\n", sw_ok);
        if (!sw_ok) pass = 0;
    }
    if (!run_boundary_cases()) pass = 0;
    else printf("T30A_BOUNDARY ok=1\n");
    {
        int n = 400;
        for (i = 0; i < n; ++i) {
            CaseParams p;
            int j;
            uint32_t rows;
            Snap ref, opt;
            zero_templates();
            p.tid = 2;
            p.entry_esp = STACK_VA + 0x30000u;
            p.arg1_table = TABLE_VA;
            p.arg2_clip = (uint32_t)rnd_range(1, 15);
            p.arg3_start = (uint32_t)rnd_range(0, 7);
            p.arg5_end = (uint32_t)rnd_range((int)p.arg3_start + 1, 12);
            p.arg4_y1 = (uint32_t)rnd_range(-100, 100);
            p.arg6_z1 = (uint32_t)rnd_range(-100, 100);
            p.arg7_a = (uint32_t)rnd_range(-100, 100);
            p.arg8_b = (uint32_t)rnd_range(-100, 100);
            p.init_ecx = (uint32_t)rnd_range(-80, 80);
            p.init_eax = (uint32_t)rnd_range(-80, 80);
            p.init_ebp = 0x7000u;
            rows = p.arg5_end + 2u;
            for (j = 0; j < (int)rows; ++j) {
                uint8_t *row = base_table + (size_t)j * 20u;
                int16_t left = (int16_t)rnd_range(-200, 300);
                int16_t right = (int16_t)rnd_range(-200, 300);
                uint32_t a = rnd(), b = rnd(), c = rnd();
                memcpy(row + 0, &left, 2); memcpy(row + 2, &right, 2);
                memcpy(row + 4, &a, 4); memcpy(row + 8, &b, 4);
                memcpy(row + 12, &c, 4); memcpy(row + 16, &a, 4);
            }
            memset(base_stack + 0x2f000, 0x5A, 0x1000);
            run_side(&p, 0, 0, &ref);
            run_side(&p, 1, 0, &opt);
            if (t30a_takes > 0u) ++g_cov_opt_ran;
            if (ref.error) ++g_cov_error;
            if (memcmp(table_mem, base_table, (size_t)(p.arg5_end - p.arg3_start) * 20u) != 0) ++g_cov_changed;
            if (p.arg5_end - p.arg3_start >= 2u) ++g_cov_multirow;
            if (!snap_equal(&ref, &opt, 0)) {
                fprintf(stderr, "T30A_RANDOM_FAIL i=%d start=%u end=%u clip=%u err=%d/%d addr=%08x/%08x\n",
                        i, p.arg3_start, p.arg5_end, p.arg2_clip,
                        ref.error, opt.error, ref.error_addr, opt.error_addr);
                pass = 0; break;
            }
        }
        printf("T30A_RANDOM cases=%d pass=%d opt_ran=%d errors=%d table_changed=%d multirow=%d\n",
               n, pass, g_cov_opt_ran, g_cov_error, g_cov_changed, g_cov_multirow);
    }
    if (!run_direct_ptr_checks()) { printf("T30A_PTR_FAIL\n"); pass = 0; }
    else printf("T30A_PTR ok=1\n");
    if (!run_cost(30000, 0)) pass = 0;
    if (!run_cost(5000, 1)) pass = 0;
    {
        CaseParams p; Snap ref, opt;
        memset(&p, 0, sizeof(p));
        p.tid = 3; p.entry_esp = STACK_VA + 0x30000u;
        p.arg1_table = TABLE_VA; p.arg2_clip = 8; p.arg3_start = 0; p.arg5_end = 8;
        p.init_ecx = 0; p.init_eax = 0; p.init_ebp = 0x7000;
        zero_templates();
        run_side(&p, 0, 0, &ref);
        run_side(&p, 1, 0, &opt);
        if (!snap_equal(&ref, &opt, 0) || t30a_takes != 0) {
            printf("T30A_THREAD_FAIL takes=%u\n", t30a_takes); pass = 0;
        } else printf("T30A_THREAD ok=1\n");
    }
    printf("T30A_DIFF pass=%d\n", pass);
    return pass ? 0 : 1;
}
