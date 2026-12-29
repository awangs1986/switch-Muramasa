/* PLANB T30-A: opt-in per-worker stack translation window (included from
 * b04_probe.c after obj_watch_on).  No file or environment access occurs in
 * the hot path; b04_t30a_init() reads the independent marker once. */
int b04_t30a_on;
static volatile uint32_t t30a_registered, t30a_takes, t30a_declines;
typedef struct { uint32_t va, bytes; uint8_t *base; } T30ASlot;
static T30ASlot t30a_slots[B04_LIVE_MAX];

void b04_t30a_init(void)
{
    char mode[24] = {0};
    b04_t30a_on = 0;
#ifdef __SWITCH__
    FILE *f = fopen("sdmc:/muramasa/b04-t30a.txt", "rb");
    if (f) {
        if (!fgets(mode, sizeof(mode), f)) mode[0] = 0;
        fclose(f);
    }
#else
    {
        const char *v = getenv("B04_T30A");
        if (v && strlen(v) < sizeof(mode)) memcpy(mode, v, strlen(v) + 1u);
    }
#endif
    mode[strcspn(mode, "\r\n")] = 0;
    if (!strcmp(mode, "on") || !strcmp(mode, "1")) b04_t30a_on = 1;
}

void b04_t30a_stack_register(unsigned tid, uint32_t guest_stack, uint32_t size)
{
    if (tid == 0u || tid >= B04_LIVE_MAX) return;
    memset(&t30a_slots[tid], 0, sizeof(t30a_slots[tid]));
    if (!b04_t30a_on || size < 0x100u) return;
    {
        GuestHeapAlloc *a = find_alloc_by_guest(guest_stack, 1u);
        if (a && a->active && a->native_ptr && a->guest_va == guest_stack &&
            /* The CRT pads guest_size, never expose the padding. */
            a->requested_size == size && a->guest_size >= size &&
            size - 1u <= UINT32_MAX - guest_stack && !((uintptr_t)a->native_ptr & 7u)) {
            t30a_slots[tid].va = guest_stack;
            t30a_slots[tid].bytes = size;
            t30a_slots[tid].base = (uint8_t *)a->native_ptr;
            b04_p2_atomic_add(&t30a_registered, 1u);
        }
    }
}

void b04_t30a_stack_unregister(unsigned tid)
{
    if (tid < B04_LIVE_MAX) memset(&t30a_slots[tid], 0, sizeof(t30a_slots[tid]));
}

int b04_t30a_take_slow(void)
{
    unsigned tid = (unsigned)b04_thread_id;
    const T30ASlot *s;
    uint32_t off;
    if (!b04_t30a_on || b04_mem_bookkeeping || b04_pc_diag_active ||
        watch_active || startupinfo_watch_active || obj_watch_on ||
        b04_slot_on || b04_t13_mode != 0u || tid == 0u || tid >= B04_LIVE_MAX) {
        b04_p2_atomic_add(&t30a_declines, 1u);
        return 0;
    }
    s = &t30a_slots[tid];
    if (!s->base || (g_esp & 7u) != 0u || g_esp < s->va) {
        b04_p2_atomic_add(&t30a_declines, 1u);
        return 0;
    }
    off = g_esp - s->va;
    if (off < 0x80u || s->bytes <= off || s->bytes - off < 0x80u) {
        b04_p2_atomic_add(&t30a_declines, 1u);
        return 0;
    }
    b04_p2_atomic_add(&t30a_takes, 1u);
    return 1;
}

uint8_t *b04_t30a_slow(uint32_t va, unsigned width)
{
    return b04_mem_ptr(va, width);
}

T30ASpan b04_t30a_stack_span(void)
{
    T30ASpan s = {0, 0, NULL};
    unsigned tid = (unsigned)b04_thread_id;
    if (tid > 0u && tid < B04_LIVE_MAX && t30a_slots[tid].base) {
        s.start = t30a_slots[tid].va;
        s.bytes = t30a_slots[tid].bytes;
        s.base = t30a_slots[tid].base;
    }
    return s;
}

void b04_t30a_report(void)
{
    char line[224];
    if (!b04_t30a_on) return;
    snprintf(line, sizeof(line),
             "T30A mode=%d registered=%u takes=%u declines=%u ptr=stack-window fallback=original",
             b04_t30a_on, b04_p2_atomic_add(&t30a_registered, 0),
             b04_p2_atomic_add(&t30a_takes, 0),
             b04_p2_atomic_add(&t30a_declines, 0));
    fprintf(stderr, "%s\n", line);
    b04_sw_evidence(line);
}
