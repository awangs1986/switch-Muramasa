/* Capture the same upload that feeds T26. Keep the regular five captures
 * and stop condition unchanged. This optional, bounded flight recorder
 * covers the last punctuation and the indicator, before UI compositing. */
#define S10_ROI_CAP 256u
#define S10_ROI_BYTES (51u*20u*4u)
typedef struct {
    uint64_t tick;
    uint32_t seq;
    volatile uint32_t ready;
    uint8_t data[S10_ROI_BYTES];
} S10Shot;
static S10Shot *s10_shots;
static volatile uint32_t s10_next;
static volatile uint64_t s10_glyph_done;
static void s10_roi_init(void)
{
    if(t26_read_on_option("sdmc:/muramasa/b04-s10-roi.txt",NULL))
        s10_shots=(S10Shot*)calloc(S10_ROI_CAP,sizeof(*s10_shots));
}
static void s10_glyph_written(uint32_t ch)
{
    uint64_t end=__atomic_load_n(&t26_route_endglyph,__ATOMIC_ACQUIRE);
    if(s10_shots && end && ch==0xd6c5u){
        uint64_t zero=0;
        __atomic_compare_exchange_n(&s10_glyph_done,&zero,b04_t26_tick(),0,
                                    __ATOMIC_RELEASE,__ATOMIC_RELAXED);
    }
}
static void s10_roi_capture(const uint8_t *pixels,unsigned seq,uint64_t tick)
{
    if(!s10_shots || !seq || b04_t26_ld32(&t26_route_dumped))return;
    uint64_t end=__atomic_load_n(&t26_route_endglyph,__ATOMIC_ACQUIRE);
    if(!end || tick<end || tick-end>53760000ull)return;
    uint32_t i=__atomic_fetch_add(&s10_next,1u,__ATOMIC_RELAXED);
    if(i>=S10_ROI_CAP)return;
    S10Shot *s=s10_shots+i;
    s->tick=tick;
    s->seq=seq;
    for(unsigned y=0;y<20;y++)
        memcpy(s->data+y*204u,pixels+((459u+y)*1024u+527u)*4u,204u);
    b04_t26_st32(&s->ready,1u);
}
static void s10_roi_dump(void)
{
    if(!s10_shots)return;
    uint32_t count=b04_t26_ld32(&s10_next),saved=0;
    FILE *f=fopen("sdmc:/muramasa/route26-s10.bin","wbx");
    if(!f)return;
    for(unsigned i=0;i<count && i<S10_ROI_CAP;i++){
        S10Shot *s=s10_shots+i;
        if(!b04_t26_ld32(&s->ready))continue;
        if(fwrite(&s->seq,4,1,f)!=1 || fwrite(&s->tick,8,1,f)!=1 ||
           fwrite(s->data,S10_ROI_BYTES,1,f)!=1)break;
        saved++;
    }
    int rc=fclose(f);
    char msg[168];
    snprintf(msg,sizeof msg,"S10_ROI requested=%u saved=%u glyph=%llu ok=%u",
             count,saved,(unsigned long long)__atomic_load_n(&s10_glyph_done,__ATOMIC_ACQUIRE),
             (unsigned)(!rc && count && saved==count));
    t26_route_evidence(msg);
}
