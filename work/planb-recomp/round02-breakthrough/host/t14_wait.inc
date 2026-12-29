/* Slow WSO receipts, producer-owned until published. Never write to SD
 * inside the sync or object locks. No extra wait, release or signal. */
enum { T14_WAIT_CAP=64 };
typedef struct {
    uint32_t site,token,ms,kind,owner,frame,gate,ret;
    uint64_t begin,us;
} T14WaitSpan;
typedef struct {
    T14WaitSpan rows[T14_WAIT_CAP];
    volatile uint64_t published;
    unsigned used,drained;
} T14WaitTrace;
static T14WaitTrace t14_wait_trace[B04_LIVE_MAX];
static void t14_wait_mark(T14WaitSpan *s,const B04PlatformCall *pc,uint32_t token,uint32_t ms)
{
    const B04GuestHandle *h=find_guest_handle(token);
    s->site=pc->site;
    s->token=token;
    s->ms=ms;
    s->kind=h?(uint32_t)h->kind:0u;
    s->owner=h && h->kind==B04_HANDLE_MUTEX?h->mutex_owner:0u;
    s->frame=b04_frame_counter;
    s->gate=b04_diag_gate_sets;
    s->begin=b04_p2_now_us();
}
static void t14_wait_done(unsigned tid,T14WaitSpan *s)
{
    s->us=b04_p2_now_us()-s->begin;
    if (s->us<1500u || tid>=B04_LIVE_MAX) return;
    T14WaitTrace *state=&t14_wait_trace[tid];
    if (state->used>=T14_WAIT_CAP) return;
    s->ret=g_eax;
    state->rows[state->used++]=*s;
#ifdef _MSC_VER
    InterlockedExchange64((volatile LONG64*)&state->published,state->used);
#else
    __atomic_store_n(&state->published,state->used,__ATOMIC_RELEASE);
#endif
}
static void t14_wait_report(void)
{
    if (!(b04_t08_flags&T08_MEASURE)) return;
    for (unsigned t=0;t<B04_LIVE_MAX;++t) {
        T14WaitTrace *state=&t14_wait_trace[t];
#ifdef _MSC_VER
        unsigned n=(unsigned)t08_add(&state->published,0);
#else
        unsigned n=(unsigned)__atomic_load_n(&state->published,__ATOMIC_ACQUIRE);
#endif
        while (state->drained<n) {
            const T14WaitSpan *s=&state->rows[state->drained++];
            char line[280];
            snprintf(line,sizeof(line),"T14_WAIT tid=%u frame=%u gate=%u site=%08x token=%08x "
                "kind=%u owner_plus_one=%u ms=%u ret=%08x begin_us=%llu span_us=%llu sample=%u cap=%u",
                t,s->frame,s->gate,s->site,s->token,s->kind,s->owner,s->ms,s->ret,
                (unsigned long long)s->begin,(unsigned long long)s->us,state->drained,T14_WAIT_CAP);
            t08_emit(line);
        }
    }
}
