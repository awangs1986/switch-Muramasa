/* M9 statistics preserve the existing 120-interval samples and rank.
 * Only sort/format/flush ownership changes in 'defer'. The writer does
 * not own any queue memory after publication. */
#include "s11_stats.h"
enum { S11_M9_LOG=128 };
typedef struct {
    unsigned seq;
    uint64_t start,write_start,write_end;
    _Atomic uint64_t producer_end;
    atomic_uint recorded;
} S11Timing;
static unsigned s11_log_mode;
static S11Queue s11_queue;
static S11Timing s11_timing[S11_M9_LOG];
static atomic_uint s11_lost,s11_produced,s11_logged;
static int s11_trace_log;
void b04_s11_m9_init(void)
{
    char opt[24]={0};
    FILE *f=fopen("sdmc:/muramasa/b04-s11-m9.txt","rb");
    if(!f)return;
    if(fgets(opt,sizeof opt,f))opt[strcspn(opt,"\r\n \t")]=0;
    fclose(f);
    if(!strcmp(opt,"profile"))s11_log_mode=1;
    if(!strcmp(opt,"defer"))s11_log_mode=2;
    if(s11_log_mode)s11_trace_log=marker("sdmc:/muramasa/b04-s11-trace.txt");
}
static void s11_log_batch(S11Batch *b)
{
    qsort(b->gaps,S11_M9_PERIOD,sizeof(uint64_t),cmp_ticks);
    qsort(b->cost,S11_M9_PERIOD,sizeof(uint64_t),cmp_ticks);
    double us=1000000.0/armGetSystemTickFreq();
    char msg[256];
    snprintf(msg,sizeof msg,"M9 mode=%s n=120 mean_work_us=%.2f p95_work_us=%.2f "
             "p95_gap_us=%.2f skipped=%u ui=%u",b->mode,b->total*us/S11_M9_PERIOD,
             b->cost[113]*us,b->gaps[113]*us,b->skipped,b->ui);
    uint64_t begin=s11_trace_log?armGetSystemTick():0u;
    b04_sw_evidence(msg);
    if(s11_trace_log && b->serial<S11_M9_LOG){
        S11Timing *t=s11_timing+b->serial;
        t->write_end=armGetSystemTick();
        t->seq=b->seq;
        t->start=b->start;
        t->write_start=begin;
        atomic_store_explicit(&t->recorded,1,memory_order_release);
    }
    atomic_fetch_add_explicit(&s11_logged,1,memory_order_relaxed);
}
static void s11_m9_sample(const char *mode,uint64_t active_ticks,uint64_t now,unsigned seq)
{
    static uint64_t last;
    static unsigned n;
    static S11Batch b;
    if(!last){last=now;return;}
    b.gaps[n]=now-last;
    last=now;
    b.cost[n++]=active_ticks;
    b.total+=active_ticks;
    if(n!=S11_M9_PERIOD)return;
    b.start=s11_trace_log?armGetSystemTick():0u;
    b.seq=seq;
    b.skipped=atomic_load_explicit(&g.skipped,memory_order_relaxed);
    b.ui=g.ui_draws;
    b.serial=atomic_fetch_add_explicit(&s11_produced,1,memory_order_relaxed);
    snprintf(b.mode,sizeof b.mode,"%s",mode);
    if(s11_log_mode==2){
        if(!s11_put(&s11_queue,&b))
            atomic_fetch_add_explicit(&s11_lost,1,memory_order_relaxed);
    }else s11_log_batch(&b);
    if(s11_trace_log && b.serial<S11_M9_LOG)
        atomic_store_explicit(&s11_timing[b.serial].producer_end,armGetSystemTick(),memory_order_release);
    b.total=0;
    n=0;
}
void b04_m9_sample(const char *mode,uint64_t active_ticks,uint64_t now)
{
    s11_m9_sample(mode,active_ticks,now,0);
}
void b04_s11_m9_drain(void)
{
    if(s11_log_mode!=2)return;
    static S11Batch b;
    for(unsigned i=0;i<S11_M9_CAP && s11_get(&s11_queue,&b);i++)s11_log_batch(&b);
}
void b04_s11_m9_finish(void)
{
    if(!s11_log_mode)return;
    b04_s11_m9_drain();
    uint32_t total=atomic_load_explicit(&s11_produced,memory_order_acquire);
    unsigned written=0;
    if(s11_trace_log){
        FILE *f=fopen("sdmc:/muramasa/b04-s11-m9.csv","wx");
        if(f){
            fprintf(f,"serial,seq,start,producer_end,write_start,write_end\n");
            for(unsigned i=0;i<total && i<S11_M9_LOG;i++){
                const S11Timing *t=s11_timing+i;
                if(!atomic_load_explicit(&t->recorded,memory_order_acquire))continue;
                uint64_t end=atomic_load_explicit(&t->producer_end,memory_order_acquire);
                if(!end)continue;
                fprintf(f,"%u,%u,%llu,%llu,%llu,%llu\n",i,t->seq,
                    (unsigned long long)t->start,(unsigned long long)end,
                    (unsigned long long)t->write_start,(unsigned long long)t->write_end);
                ++written;
            }
            if(fclose(f))written=0;
        }
    }
    char msg[160];
    snprintf(msg,sizeof msg,"S11_M9 mode=%u reports=%u emitted=%u lost=%u timed=%u",
             s11_log_mode,total,atomic_load(&s11_logged),atomic_load(&s11_lost),written);
    b04_sw_evidence(msg);
}
