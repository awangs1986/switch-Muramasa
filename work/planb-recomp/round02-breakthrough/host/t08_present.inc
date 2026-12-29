#include <stdatomic.h>
/* Distinct CPU / GPU receipts. READY remains the authority. A signal is a latency
 * hint, never permission to read a slot. Latest-frame modes remain
 * nonblocking. Explicit FIFO mode can wait up to 50 ms for a free slot.
 * A racing READY signal is bounded by the legacy 2 ms timeout.
 * The GPU pump needs independent fence/cursor service and stays unchanged. */
static bool t08_event_present, t08_audit, t14_fifo, t14_gpu_output;
static UEvent t14_free;
static atomic_uint t14_waiters, t14_pressure, t14_timeouts;
static atomic_uint_fast64_t t14_block_ticks, t14_block_max;
static uint64_t t14_ready_ticks,t14_latency_max;
static uint32_t t14_latency_bins[66],t14_latency_count;
static void t14_account_pressure(uint64_t begin)
{
    if (!begin) return;
    atomic_fetch_sub(&t14_waiters,1u);
    uint64_t dt=armGetSystemTick()-begin;
    atomic_fetch_add(&t14_block_ticks,dt);
    uint_fast64_t old=atomic_load(&t14_block_max);
    while (old<dt && !atomic_compare_exchange_weak(&t14_block_max,&old,dt)) {}
}
static unsigned t14_prefix_frames, t14_prefix_done;
static CondVar t08_ready;
static Mutex t08_ready_lock;
static _Atomic unsigned t08_generation;

static void t08_present_init(void)
{
#ifdef B04_GPU
    t14_gpu_output=sw_gpu;
#endif
    FILE *f = fopen("sdmc:/muramasa/b04-t08-present.txt","rb");
    if (!f) return;
    char b[16] = {0};
    if (fgets(b,sizeof(b),f)) {
        b[strcspn(b,"\r\n")] = 0;
        t14_fifo = !strcmp(b,"fifo") || !strcmp(b,"fifo+audit");
        t08_event_present = t14_fifo || !strcmp(b,"on") || !strcmp(b,"on+audit");
        t08_audit = !strcmp(b,"fifo+audit") || !strcmp(b,"audit") || !strcmp(b,"on+audit");
    }
    fclose(f);
    if (t08_audit) {
        FILE *cap=fopen("sdmc:/muramasa/b04-t14-samples.txt","rb");
        if (cap) {
            char extra;
            unsigned n=0;
            if (fscanf(cap,"%u %c",&n,&extra)==1 && n>=2u && n<=10000000u) {
                char line[96];
                t14_prefix_frames=n;
                snprintf(line,sizeof(line),"%s requested=%u",t14_gpu_output?"T14_GPU_CAPTURE":"T14_CAPTURE",n);
                b04_sw_evidence(line);
            }
            fclose(cap);
        }
    }
#ifdef B04_GPU
    if (t14_gpu_output) {
        t08_event_present=false;
        if (t14_fifo) {
            b04_gpu_fifo_init();
            b04_sw_evidence("T14_GPU_FIFO policy=oldest slots=3 max_wait_us=50000");
        }
        return; /* GPU fence and cursor polling remain live. */
    }
#endif
    if (t14_fifo) {
        ueventCreate(&t14_free,true);
        b04_sw_evidence("T14_FIFO policy=oldest slots=3 max_wait_us=50000");
    }
    if (t08_event_present) {
        mutexInit(&t08_ready_lock);
        condvarInit(&t08_ready);
        b04_sw_evidence("T08_PRESENT backend=cpu wake=ready timeout_us=2000");
    }
}

static void t08_notify(void)
{
    if (!t08_event_present) return;
    __atomic_add_fetch(&t08_generation,1u,__ATOMIC_RELEASE);
    if (mutexTryLock(&t08_ready_lock)) {
        condvarWakeAll(&t08_ready);
        mutexUnlock(&t08_ready_lock);
    }
}

static void t08_wait(unsigned seen)
{
    if (!t08_event_present) { svcSleepThread(2000000ull); return; }
    if (!mutexTryLock(&t08_ready_lock)) return;
    if (!g_sw_pres_stop && seen == __atomic_load_n(&t08_generation,__ATOMIC_ACQUIRE))
        (void)condvarWaitTimeout(&t08_ready,&t08_ready_lock,2000000ull);
    mutexUnlock(&t08_ready_lock);
}

/* One presenter, one monitor. Move SD writes and stderr outside the FB lock.
 * Overflow loses diagnostic rows only. No pointers to guest memory escape. */
#define T08_LOG_N 32u
static char t08_lines[T08_LOG_N][512];
static _Atomic unsigned t08_head, t08_tail;
static unsigned t08_lost;
static void t08_enqueue(const char *s)
{
    unsigned head=__atomic_load_n(&t08_head,__ATOMIC_RELAXED);
    unsigned tail=__atomic_load_n(&t08_tail,__ATOMIC_ACQUIRE);
    if (head-tail >= T08_LOG_N) { ++t08_lost; return; }
    size_t n=strlen(s);
    if (n >= sizeof(t08_lines[0])) { ++t08_lost; return; }
    memcpy(t08_lines[head % T08_LOG_N],s,n+1u);
    __atomic_store_n(&t08_head,head+1u,__ATOMIC_RELEASE);
}

static void t08_drain(void)
{
    unsigned tail=__atomic_load_n(&t08_tail,__ATOMIC_RELAXED);
    unsigned end=__atomic_load_n(&t08_head,__ATOMIC_ACQUIRE);
    while (tail != end) {
        const char *line=t08_lines[tail % T08_LOG_N];
        b04_sw_evidence(line);
        fprintf(stderr,"%s\n",line);
        ++tail;
        __atomic_store_n(&t08_tail,tail,__ATOMIC_RELEASE);
    }
}

/* One sample per returned framebufferEnd or game dkQueuePresentImage, including held frames.
 * A batch fits in a single evidence line; drain the tail after thread join.
 * Wake mode and cadence capture are independently selectable. */
typedef struct { uint32_t guest, hash; uint64_t tick; } T08Sample;
static T08Sample t08_sample[10];
static unsigned t08_used, t08_total;

static void t08_flush_samples(void)
{
    if (!t08_used) return;
    char line[512];
    int at=snprintf(line,sizeof(line),"%s first=%u lost=%u data=",
                    t14_gpu_output?"T14_GPU_SUBMIT":"T08_SUBMIT",t08_total-t08_used+1u,t08_lost);
    for (unsigned i=0;i<t08_used;++i) {
        T08Sample *v=&t08_sample[i];
        if (at<0 || (size_t)at>=sizeof(line)) break;
        at+=snprintf(line+at,sizeof(line)-(size_t)at,"%s%u/%llu/%08x",
                     i?",":"",v->guest,(unsigned long long)v->tick,v->hash);
    }
    if (at>0 && (size_t)at<sizeof(line)) t08_enqueue(line);
    else ++t08_lost;
    t08_used=0;
}

/* Display delay is measured from staging READY, not user input or scanout.
 * Histogram values are upper bounds in milliseconds. Bin 65 is overflow. */
static void t14_latency_report(void)
{
    if (!t14_latency_count) return;
    uint64_t total=0;
    unsigned p95=65;
    for (unsigned i=0;i<66u;++i) {
        total+=t14_latency_bins[i];
        if (100u*total>=95ull*t14_latency_count) {p95=i;break;}
    }
    char line[320];
    snprintf(line,sizeof(line),
        "%s fifo=%u frames=%u ready_to_end_mean_us=%llu p95_bin_ms=%u max_us=%llu "
        "full=%u timeouts=%u block_us=%llu block_max_us=%llu",
        t14_gpu_output?"T14_GPU_LATENCY":"T14_LATENCY",(unsigned)t14_fifo,t14_latency_count,(unsigned long long)(t14_ready_ticks*5/96/t14_latency_count),
        p95,(unsigned long long)(t14_latency_max*5/96),
        atomic_load(&t14_pressure),atomic_load(&t14_timeouts),
        (unsigned long long)(atomic_load(&t14_block_ticks)*5/96),
        (unsigned long long)(atomic_load(&t14_block_max)*5/96));
    t08_enqueue(line);
}

static void t08_submit(uint32_t guest,uint64_t tick,uint32_t hash,uint64_t published)
{
    if (t14_prefix_done) return;
    if (published && published<=tick) {
        uint64_t d=tick-published,bin=(d+19199u)/19200u;
        ++t14_latency_bins[bin>65u?65u:(unsigned)bin];
        t14_ready_ticks+=d;
        if (d>t14_latency_max) t14_latency_max=d;
        ++t14_latency_count;
    }
    T08Sample *p=&t08_sample[t08_used++];
    p->guest=guest; p->tick=tick; p->hash=hash;
    ++t08_total;
    if (t08_used == 10u) t08_flush_samples();
    if (t14_prefix_frames && t08_total==t14_prefix_frames) {
        /* Guest ignores WM_QUIT. This receipt certifies only a bounded
         * prefix of CPU or GPU submissions, never process exit. */
        t08_flush_samples();
        t14_latency_report();
        char line[160];
        uint32_t drops=0,overw=0;
        b04_host_stage_delivery(&drops,&overw);
        snprintf(line,sizeof(line),"%s submitted=%u lost=%u drops=%u overw=%u",
                 t14_gpu_output?"T14_GPU_PREFIX":"T14_PREFIX",t08_total,t08_lost,drops,overw);
        t08_enqueue(line);
        t14_prefix_done=1;
#ifdef B04_GPU
        b04_t11_prefix_request();
#endif
    }
}
