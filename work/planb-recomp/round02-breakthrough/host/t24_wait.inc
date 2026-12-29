/* Slow frame / script waits only. One bounded MPSC append per slow return,
 * a release flag per slot. No guest pointers, names or file paths retained. */
#ifdef __SWITCH__
enum { T24_WAIT_CAP=4096 };
typedef struct {
    uint64_t begin,end;
    uint32_t tid,kind,pc,ms,ret,kinds,ready;
} T24Wait;
static T24Wait *t24_waits;
static volatile uint32_t t24_reserved;
static inline uint64_t t24_wait_start(void)
{
    return t24_waits && (b04_thread_id==2 || b04_thread_id==3) ? armGetSystemTick() : 0;
}
static void t24_wait_done(uint64_t begin,uint32_t kind,uint32_t ms,uint32_t ret,uint32_t kinds)
{
    if (!begin) return;
    uint64_t end=armGetSystemTick();
    if (kind!=3 && end-begin<19200ull*25) return;
    unsigned i=b04_p2_atomic_add(&t24_reserved,1);
    if (i>=T24_WAIT_CAP) return;
    T24Wait *w=t24_waits+i;
    w->begin=begin; w->end=end; w->kind=kind; w->tid=b04_thread_id;
    w->pc=g_insn_pc; w->ms=ms; w->ret=ret; w->kinds=kinds;
    __atomic_store_n(&w->ready,1u,__ATOMIC_RELEASE);
}
static void t24_flush_waits(void)
{
    static FILE *out;
    static unsigned sent;
    static int failed;
    if (failed || !t24_waits) return;
    if (!out) {
        out=fopen("sdmc:/muramasa/b04-t24-wait.csv","wx");
        if (!out) { failed=1; b04_sw_evidence("T24 wait_open_failed"); return; }
        fprintf(out,"begin,end,tid,kind,pc,ms,ret,kinds\n");
    }
    unsigned prev=sent;
    while (sent<T24_WAIT_CAP && __atomic_load_n(&t24_waits[sent].ready,__ATOMIC_ACQUIRE)) {
        const T24Wait *w=t24_waits+sent;
        fprintf(out,"%llu,%llu,%u,%u,%u,%u,%u,%u\n",
                (unsigned long long)w->begin,(unsigned long long)w->end,
                w->tid,w->kind,w->pc,w->ms,w->ret,w->kinds);
        ++sent;
    }
    if (sent!=prev && (fflush(out) || ferror(out) || sent==T24_WAIT_CAP)) {
        b04_sw_evidence("T24 wait_write_failed_or_full");
        fclose(out); failed=1;
    }
}
#else
#define t24_wait_start() 0ull
#define t24_wait_done(b,k,m,r,s) ((void)(b))
#endif
