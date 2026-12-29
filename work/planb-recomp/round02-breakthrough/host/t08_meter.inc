/* Per-guest-thread nested elapsed times. Each row has a single producer.
 * Counts include completed calls only. The monitor reads relaxed cumulative
 * snapshots, never takes a lock or writes to storage on the emulation path. */
#define T08_DEPTH 48u
typedef struct { uint64_t start, children; unsigned id; unsigned t27phase; } T08Scope;
typedef struct { volatile uint64_t n, incl, self; } T08Totals;
typedef struct {
    T08Scope stack[T08_DEPTH];
    unsigned depth;
    volatile uint64_t lost;
    T08Totals sum[T08_COUNT];
} T08Thread;
static T08Thread t08_times[B04_LIVE_MAX];

static uint64_t t08_add(volatile uint64_t *p, uint64_t delta)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedExchangeAdd64((volatile LONG64 *)p,(LONG64)delta);
#else
    if (!delta) return __atomic_load_n(p,__ATOMIC_RELAXED);
    return __atomic_fetch_add(p,delta,__ATOMIC_RELAXED);
#endif
}

void b04_t08_enter(unsigned id)
{
    unsigned t = (unsigned)b04_thread_id;
    if (t >= B04_LIVE_MAX) return;
    T08Thread *th = &t08_times[t];
    unsigned d = th->depth++;
    if (d >= T08_DEPTH) { t08_add(&th->lost,1); return; }
    th->stack[d].id = id;
    th->stack[d].children = 0;
    th->stack[d].start = b04_p2_now_us();
    th->stack[d].t27phase = 0xFFFFFFFFu;
    if (b04_t27_on) {
        int ph = b04_t27_t08_phase(id);
        if (ph >= 0) {
            th->stack[d].t27phase = (unsigned)ph;
            b04_t27_enter((uint32_t)ph, id, 0, 0);
        }
    }
}

void b04_t08_leave(unsigned id)
{
    unsigned t = (unsigned)b04_thread_id;
    if (t >= B04_LIVE_MAX) return;
    T08Thread *th = &t08_times[t];
    if (!th->depth) { t08_add(&th->lost,1); return; }
    unsigned d = --th->depth;
    if (d >= T08_DEPTH) return;
    T08Scope *s = &th->stack[d];
    uint64_t elapsed = b04_p2_now_us() - s->start;
    if (s->t27phase != 0xFFFFFFFFu) {
        b04_t27_leave(s->t27phase);
        s->t27phase = 0xFFFFFFFFu;
    }
    if (s->id != id || elapsed < s->children || id >= T08_COUNT) {
        t08_add(&th->lost,1); th->depth = 0; return;
    }
    if (d) th->stack[d-1].children += elapsed;
    T08Totals *a = &th->sum[id];
    t08_add(&a->incl,elapsed);
    t08_add(&a->self,elapsed-s->children);
    t08_add(&a->n,1);
}

static void t08_unwind(void)
{
    unsigned t = (unsigned)b04_thread_id;
    if (t >= B04_LIVE_MAX || !(b04_t08_flags & T08_MEASURE)) return;
    T08Thread *th = &t08_times[t];
    t08_add(&th->lost,th->depth);
    th->depth = 0;
    b04_t27_unwind();
}
