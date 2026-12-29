/* Producer-owned counters for the measured dense gate. Restrict the
 * census to direct indirect-call sites in frame_update; descendants
 * remain inside the inclusive time, never added again. */
enum { T14_HOT_SLOTS=64 };
typedef struct { uint32_t site,target,n; uint64_t us; } T14Hot;
typedef struct {
    T14Hot data[T14_HOT_SLOTS];
    volatile uint64_t sealed,reported;
    uint32_t overflow;
} T14HotWindow;
static T14HotWindow t14_hot[B04_LIVE_MAX];
static void t14_hot_add(unsigned tid,uint32_t site,uint32_t target,uint64_t elapsed)
{
    if (tid>=B04_LIVE_MAX || site<0x44b850u || site>=0x44bc00u) return;
    unsigned gate=b04_diag_gate_sets;
    if (gate<21u) return;
    T14HotWindow *w=&t14_hot[tid];
    if (t08_add(&w->sealed,0)) return;
    if (gate>26u) {
#ifdef _MSC_VER
        InterlockedExchange64((volatile LONG64*)&w->sealed,1);
#else
        __atomic_store_n(&w->sealed,1u,__ATOMIC_RELEASE);
#endif
        return;
    }
    unsigned slot=((site>>1)^(target>>4))&(T14_HOT_SLOTS-1u);
    for (unsigned n=0;n<T14_HOT_SLOTS;++n) {
        T14Hot *hot=&w->data[slot];
        if (!hot->n || (hot->site==site && hot->target==target)) {
            hot->site=site;hot->target=target;
            ++hot->n; hot->us+=elapsed;
            return;
        }
        slot=(slot+1u)&(T14_HOT_SLOTS-1u);
    }
    ++w->overflow;
}

static void t14_hot_report(void)
{
    for (unsigned i=0;i<B04_LIVE_MAX;++i) {
        T14HotWindow *w=&t14_hot[i];
#ifdef _MSC_VER
        if (!t08_add(&w->sealed,0)) continue;
#else
        if (!__atomic_load_n(&w->sealed,__ATOMIC_ACQUIRE)) continue;
#endif
        if (t08_add(&w->reported,1)) continue;
        for (unsigned k=0;k<T14_HOT_SLOTS;k++) {
            const T14Hot *h=&w->data[k];
            if (!h->n) continue;
            char line[160];
            snprintf(line,sizeof(line),"T14_HOT tid=%u site=%08x target=%08x calls=%u us=%llu overflow=%u",
                     i,h->site,h->target,h->n,(unsigned long long)h->us,w->overflow);
            t08_emit(line);
        }
    }
}
