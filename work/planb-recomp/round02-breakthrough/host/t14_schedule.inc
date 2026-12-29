/* A short, bounded poll after a recent job can avoid sleeping between
 * layers. Thread priority, core placement, script waits and the frame
 * clock are unchanged. This policy only mediates the two raster helpers.
 *
 * The sleeper publishes intent before checking the predicate again.
 * The notifier publishes the state before looking for that intent. Both
 * pairs use sequential consistency so both reads cannot miss. A stale
 * auto-reset event is harmless: a signal never owns rows. Each transition
 * to RUNNING must still win the original compare/exchange. */
static unsigned t14_poll_ticks;
static int t14_pending(unsigned s)
{
    return s==T14_POSTED || s==T14_STOPPED;
}
static void t14_sleep_helper(T14Worker *w,unsigned hot)
{
    if (hot && t14_poll_ticks) {
        uint64_t begin=armGetSystemTick();
        do {
            for (unsigned i=0;i<32u;i++) {
                unsigned s=atomic_load_explicit(&w->state,memory_order_relaxed);
                if (t14_pending(s)) return;
            }
        } while (armGetSystemTick()-begin<t14_poll_ticks);
    }
    if (t14_poll_ticks) {
        atomic_store_explicit(&w->asleep,1u,memory_order_seq_cst);
        if (!t14_pending(atomic_load_explicit(&w->state,memory_order_seq_cst)))
            (void)waitSingle(waiterForUEvent(&w->wake),50000000ll);
        atomic_store_explicit(&w->asleep,0u,memory_order_seq_cst);
    } else (void)waitSingle(waiterForUEvent(&w->wake),50000000ll);
}
static void t14_finish_signal(T14Worker *w)
{
    if (t14_poll_ticks) {
        atomic_store_explicit(&w->state,T14_DONE,memory_order_seq_cst);
        if (atomic_load_explicit(&w->joining,memory_order_seq_cst))
            ueventSignal(&w->complete);
    } else {
        atomic_store_explicit(&w->state,T14_DONE,memory_order_release);
        ueventSignal(&w->complete);
    }
}
static void t14_wake_worker(T14Worker *w)
{
    if (t14_poll_ticks) {
        atomic_store_explicit(&w->state,T14_POSTED,memory_order_seq_cst);
        if (atomic_load_explicit(&w->asleep,memory_order_seq_cst))
            ueventSignal(&w->wake);
        else ++w->no_signal;
    } else {
        atomic_store_explicit(&w->state,T14_POSTED,memory_order_release);
        ueventSignal(&w->wake);
    }
}
static void t14_wait_worker(T14Worker *w)
{
    if (t14_poll_ticks && atomic_load_explicit(&w->state,memory_order_acquire)!=T14_DONE) {
        uint64_t begin=armGetSystemTick();
        do {
            for (unsigned i=0;i<32u;++i)
                if (atomic_load_explicit(&w->state,memory_order_acquire)==T14_DONE) {
                    ++w->spin_join;
                    return;
                }
        } while (armGetSystemTick()-begin<t14_poll_ticks);
        atomic_store_explicit(&w->joining,1u,memory_order_seq_cst);
        while (atomic_load_explicit(&w->state,memory_order_seq_cst)!=T14_DONE)
            (void)waitSingle(waiterForUEvent(&w->complete),1000000ll);
        atomic_store_explicit(&w->joining,0u,memory_order_seq_cst);
    } else {
        while (atomic_load_explicit(&w->state,memory_order_acquire)!=T14_DONE)
            (void)waitSingle(waiterForUEvent(&w->complete),1000000ll);
    }
}

typedef struct {
    uint64_t calls,wall,main,join,lag[2],worker[2],ran[2],reclaimed[2],tail;
} T14Schedule;
static T14Schedule t14_schedule[5];
static void t14_cost_schedule(unsigned kind,uint64_t begin,uint64_t issued,uint64_t local,uint64_t end)
{
    if (kind>=5u || b04_diag_gate_sets<21u || b04_diag_gate_sets>26u) return;
    T14Schedule *s=t14_schedule+kind;
    ++s->calls;
    s->wall+=end-begin;
    s->main+=local-issued;
    s->join+=end-local;
    uint64_t last=local;
    for (unsigned i=0;i<bands->count;++i) {
        T14Worker *w=&bands->helper[i];
        if (!t14_team.chunk && w->first==w->end) continue;
        if (!w->started) {++s->reclaimed[i];continue;}
        ++s->ran[i];
        if (w->started>=w->posted) s->lag[i]+=w->started-w->posted;
        if (w->ended>=w->started) s->worker[i]+=w->ended-w->started;
        if (w->ended>last) last=w->ended;
    }
    if (last<end) s->tail+=end-last;
}

static void t14_schedule_report(void)
{
    char line[400];
    T14Worker *a=&bands->helper[0],*b=&bands->helper[1];
    if (t14_poll_ticks) {
        snprintf(line,sizeof(line),"T14_SPIN ticks=%u no_signal1=%u no_signal2=%u fast_join1=%u fast_join2=%u",
                 t14_poll_ticks,a->no_signal,b->no_signal,a->spin_join,b->spin_join);
        b04_sw_evidence(line);
    }
    if (!(b04_t08_flags&T08_MEASURE)) return;
    for (unsigned k=0;k<5;k++) {
        const T14Schedule *s=&t14_schedule[k];
        if (!s->calls) continue;
#define T14_DURATION(t) ((unsigned long long)t11_us(t))
        snprintf(line,sizeof(line),"T14_SYNC kind=%u calls=%llu wall_us=%llu main_us=%llu join_us=%llu "
                 "tail_us=%llu ran1=%llu ran2=%llu take1=%llu take2=%llu lag1_us=%llu lag2_us=%llu "
                 "worker1_us=%llu worker2_us=%llu",
                 k,(unsigned long long)s->calls,T14_DURATION(s->wall),T14_DURATION(s->main),T14_DURATION(s->join),
                 T14_DURATION(s->tail),(unsigned long long)s->ran[0],(unsigned long long)s->ran[1],
                 (unsigned long long)s->reclaimed[0],(unsigned long long)s->reclaimed[1],
                 T14_DURATION(s->lag[0]),T14_DURATION(s->lag[1]),
                 T14_DURATION(s->worker[0]),T14_DURATION(s->worker[1]));
#undef T14_DURATION
        b04_sw_evidence(line);
    }
}
