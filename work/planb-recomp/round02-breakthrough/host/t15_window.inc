/* Diagnostic only. Each fresh GPU game submit is sampled once. Single
 * producer (presenter); monitor drains the immutable prefix off-thread. */
#include <stdatomic.h>
typedef struct { uint64_t end, ready; uint32_t seq; } T15Sample;
static T15Sample window_samples[16384];
static atomic_uint window_on,window_count;
static FILE *window_log;
static unsigned window_sent;
static void window_open(void) {
    FILE *flag=fopen("sdmc:/muramasa/b04-play-window.txt","rb");
    if (!flag) return;
    fclose(flag);
    window_log=fopen("sdmc:/muramasa/b04-play-window.csv","wx");
    if (!window_log) { b04_sw_evidence("PLAY_WINDOW open_failed"); return; }
    fprintf(window_log,"index,seq,ready_tick,submit_tick\n");
    atomic_store(&window_on,1u);
    b04_sw_evidence("PLAY_WINDOW enabled");
}
static void window_submit(uint32_t seq,uint64_t ready,uint64_t end) {
    if (!atomic_load_explicit(&window_on,memory_order_relaxed)) return;
    unsigned n=atomic_load_explicit(&window_count,memory_order_relaxed);
    if(n>=16384u) {atomic_store(&window_on,2u);return;}
    window_samples[n]=(T15Sample){end,ready,seq};
    atomic_store_explicit(&window_count,n+1,memory_order_release);
}
static void window_flush(void) {
    if(!window_log) return;
    unsigned end=atomic_load_explicit(&window_count,memory_order_acquire);
    if(end==window_sent) return;
    while(window_sent<end) {
        const T15Sample *s=&window_samples[window_sent];
        fprintf(window_log,"%u,%u,%" PRIu64 ",%" PRIu64 "\n",window_sent,s->seq,s->ready,s->end);
        ++window_sent;
    }
    if(fflush(window_log)!=0 || ferror(window_log)) {
        b04_sw_evidence("PLAY_WINDOW write_failed");
        fclose(window_log);window_log=NULL;atomic_store(&window_on,0);
    } else if(end==16384u) b04_sw_evidence("PLAY_WINDOW capacity");
}
void b04_window_mark(const char *type,const char *detail) {
    if(!atomic_load_explicit(&window_on,memory_order_relaxed)) return;
    char row[200];
    snprintf(row,sizeof(row),"PLAY_MARK tick=%" PRIu64 " frame=%u scene=%d %s %.90s",
             armGetSystemTick(),b04_frame_count(),b04_ui_scene_mode(),type,detail);
    b04_sw_evidence(row);
}
