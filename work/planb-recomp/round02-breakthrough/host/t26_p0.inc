/* PLANB T26 P0 candidate: scoped per-waiter UEvent parking for b04_sync_wait.
 *
 * Default OFF (sdmc:/muramasa/b04-t26-p0.txt = native / B04_T26_P0=native).
 * The existing libnx Mutex+CondVar path is the fallback.  This module does
 * not touch guest predicates, event auto-reset state, handle generations,
 * deadlines or request values: callers still inspect the real object state
 * and callers still loop against their original deadline.  It only replaces
 * the internal global mutex/condvar hint used by b04_sync_wait, which T26
 * evidence showed spending hundreds of ms in mutexTryLock acquisition.
 */
#ifndef B04_T26_P0_INC
#define B04_T26_P0_INC

static int b04_t26_p0_on;
extern void b04_sw_evidence(const char *text);

#ifdef __SWITCH__
#define B04_T26_P0_SLOTS 64u
typedef struct {
    UEvent ev;
    volatile int armed;
    uint32_t owner;
} B04T26P0Slot;
static B04T26P0Slot b04_t26_p0_slots[B04_T26_P0_SLOTS];
static int b04_t26_p0_ready;
static uint64_t b04_t26_p0_waits;
static uint64_t b04_t26_p0_wakes;
static uint64_t b04_t26_p0_timeouts;
static uint64_t b04_t26_p0_races;
static uint64_t b04_t26_p0_fallbacks;

static int b04_t26_p0_opt_on(void)
{
    char buf[32] = {0};
    FILE *f = fopen("sdmc:/muramasa/b04-t26-p0.txt", "rb");
    if (f != NULL) {
        if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
        fclose(f);
    }
    buf[strcspn(buf, "\r\n \t")] = 0;
    return buf[0] != 0 && strcmp(buf, "0") != 0 &&
           strcmp(buf, "off") != 0;
}

static void b04_t26_p0_init(void)
{
    unsigned i;
    if (b04_t26_p0_ready) return;
    b04_t26_p0_on = b04_t26_p0_opt_on();
    for (i = 0u; i < B04_T26_P0_SLOTS; ++i) {
        __atomic_store_n(&b04_t26_p0_slots[i].armed, 0, __ATOMIC_RELAXED);
        b04_t26_p0_slots[i].owner = 0u;
        ueventCreate(&b04_t26_p0_slots[i].ev, true);
    }
    b04_t26_p0_ready = 1;
    if (!b04_t26_p0_on) return;
    b04_sw_evidence("T26_P0 mode=native waiter=per_thread_uevent");
}

static int b04_t26_p0_wait(uint64_t seen_seq, uint64_t timeout_ns)
{
    int tid = b04_thread_id;
    B04T26P0Slot *s;
    Result rc;
    if (!b04_t26_p0_on || !b04_t26_p0_ready) return -1;
    if (tid < 0 || (unsigned)tid >= B04_T26_P0_SLOTS) {
        ++b04_t26_p0_fallbacks;
        return -1;
    }
    s = &b04_t26_p0_slots[tid];
    /* Register, then re-check the sequence.  Both sides use seq_cst so a
     * wake either changes the sequence we observe or sees this waiter armed.
     * Auto-clear UEvent is private to this thread; clearing before arming
     * discards a stale hint from an older wait. */
    ueventClear(&s->ev);
    s->owner = (uint32_t)tid;
    __atomic_store_n(&s->armed, 1, __ATOMIC_SEQ_CST);
    if (b04_sync_seq_now() != seen_seq) {
        __atomic_store_n(&s->armed, 0, __ATOMIC_SEQ_CST);
        ++b04_t26_p0_races;
        return 1;
    }
    ++b04_t26_p0_waits;
    rc = waitSingle(waiterForUEvent(&s->ev), timeout_ns);
    __atomic_store_n(&s->armed, 0, __ATOMIC_SEQ_CST);
    (void)rc;
    if (b04_sync_seq_now() != seen_seq) {
        ++b04_t26_p0_wakes;
        return 1;
    }
    ++b04_t26_p0_timeouts;
    return 0;
}

static void b04_t26_p0_wake_all(void)
{
    unsigned i;
    for (i = 0u; i < B04_T26_P0_SLOTS; ++i) {
        if (__atomic_load_n(&b04_t26_p0_slots[i].armed, __ATOMIC_SEQ_CST))
            ueventSignal(&b04_t26_p0_slots[i].ev);
    }
}

static void b04_t26_p0_report(void)
{
    char line[192];
    if (!b04_t26_p0_on) return;
    snprintf(line, sizeof(line),
             "T26_P0_STATS waits=%llu wakes=%llu timeouts=%llu races=%llu fallbacks=%llu",
             (unsigned long long)b04_t26_p0_waits,
             (unsigned long long)b04_t26_p0_wakes,
             (unsigned long long)b04_t26_p0_timeouts,
             (unsigned long long)b04_t26_p0_races,
             (unsigned long long)b04_t26_p0_fallbacks);
    b04_sw_evidence(line);
}
#else
static void b04_t26_p0_init(void) { b04_t26_p0_on = 0; }
static int b04_t26_p0_wait(uint64_t seen_seq, uint64_t timeout_ns)
{ (void)seen_seq; (void)timeout_ns; return -1; }
static void b04_t26_p0_wake_all(void) { }
static void b04_t26_p0_report(void) { }
#endif

#endif /* B04_T26_P0_INC */
