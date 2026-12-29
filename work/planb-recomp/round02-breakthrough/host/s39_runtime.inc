/* S39: diagnostics only. No effect on the engine cursor or dispatch.
   The configuration writer lease (S36) stays live until s39_leave(). */
#include "s38/s38_plan.c"
#include "s38/s38_shadow.c"
#include "s38/s38_capture.c"
#define S39_ABI 0x390001u
#define S39_LIMIT (1024u*1024u)
#define S39_ROWS 4096u
#define S39_SOURCES 32u
#define S39_BYTES (2u*1024u*1024u)
typedef struct {
    S38Capture cap;
    S38Shadow shadow;
    uint32_t epoch, seq, attempts, skipped, completed, plan, hits;
    uint64_t scanned;
} S39Run;
static S39Run s39_log[S39_SOURCES], *s39_now;
static uint8_t *s39_buf, *s39_pack;
static S38Row *s39_store;
static uint32_t s39_mode, s39_size, s39_num, s39_va, s39_reject, s39_bad;
static const uint8_t *s39_ptr;
static void s39_start(void)
{
    if (!s36_owner_is_full()) return;
    FILE *f=fopen("sdmc:/muramasa/b04-s39-control.dat","rb");
    if(!f) return;
    uint8_t id[4];
    int ok=fread(id,1,4,f)==4;
    unsigned mode=!ok?0:!memcmp(id,"S39C",4)?1:!memcmp(id,"S39V",4)?2:0;
    if (mode==2) {
        s39_pack=malloc(S39_BYTES);
        if (!s39_pack) mode=0;
        else {
            s39_size=(uint32_t)fread(s39_pack,1,S39_BYTES,f);
            if(s39_size<64 || s39_size>=S39_BYTES) mode=0;
        }
    }
    if(fgetc(f)!=EOF || ferror(f)) mode=0;
    if(fclose(f)) mode=0;
    if(mode){
        s39_buf=malloc(S39_LIMIT);
        s39_store=calloc(S39_SOURCES*S39_ROWS,sizeof(S38Row));
        if(!s39_store || !s39_buf) mode=0;
    }
    if(!mode){
        free(s39_buf); free(s39_store); free(s39_pack);
        s39_buf=NULL; s39_store=NULL; s39_pack=NULL;
        b04_sw_evidence("S39_INIT invalid=1");
        return;
    }
    s39_mode=mode;
    b04_sw_evidence(mode==1?"S39_INIT capture":"S39_INIT shadow");
}
static void s39_enter(uint32_t va39,const uint8_t *ptr39,uint32_t bytes39,const uint8_t *sha39)
{
    if(!s39_mode || b04_thread_id!=3 || !s36_cur()) return;
    if(s36_cfg_depth!=1 || s39_now){ if(s39_now)s39_now->cap.valid=0; ++s39_reject; return; }
    S36Outer *o39=s36_cur();
    if(!ptr39 || !sha39 || !bytes39 || bytes39>S39_LIMIT || va39>UINT32_MAX-bytes39 ||
       s39_num>=S39_SOURCES || !o39->outer_seq){++s39_reject;return;}
    S39Run *r39=&s39_log[s39_num];
    if(!s38_capture_begin(&r39->cap,s39_store+s39_num*S39_ROWS,S39_ROWS,S39_ABI,bytes39,sha39,o39->outer_seq)){
        ++s39_reject; return;
    }
    ++s39_num;
    r39->seq=o39->outer_seq; r39->epoch=o39->gate_epoch;
    memcpy(s39_buf,ptr39,bytes39);
    s39_va=va39;s39_ptr=ptr39;s39_now=r39;
    if(s39_mode==2){
        uint32_t pos=0;
        while(pos<s39_size){
            if(s39_size-pos<64u){++s39_bad;break;}
            const uint8_t *b39=s39_pack+pos;
            uint32_t n39=s38_read_u32le(b39+24);
            if(n39>s39_size-pos-64u){++s39_bad;break;}
            if(!memcmp(b39+32,sha39,32)){
                if(r39->plan || !s38_shadow_start(&r39->shadow,b39,64u+n39,S39_ABI,bytes39,sha39,r39->seq)){
                    ++s39_bad; s38_shadow_invalidate(&r39->shadow); break;
                }
                r39->plan=1;
            }
            pos+=64u+n39;
        }
    }
}
/* Pure begin: search ONLY. r39->cap.digest identifies the original full
   source. Match the exact read window including the potential two-byte tail.
   start39 is the '{' VA, end39 the inclusive closing '}' VA from balance. */
static void s39_note(uint32_t root39,const uint8_t *base39,uint32_t avail39,
                     uint32_t start39,uint32_t end39,uint32_t cursor39)
{
    if(!s39_mode || b04_thread_id!=3 || !s39_now)return;
    S39Run *r39=s39_now;
    ++r39->attempts;
    if(!r39->cap.valid || s36_cfg_depth!=1 || !base39 || start39<root39 ||
       end39<start39 || end39-start39<=6u || end39-root39>=avail39 ||
       start39<s39_va || end39-s39_va>=r39->cap.size ||
       cursor39<start39 || cursor39>end39-6u){
        ++r39->skipped;return;
    }
    uint32_t at39=start39-s39_va, limit39=end39-s39_va+1u;
    const uint8_t *span39=base39+(start39-root39);
    if(span39!=s39_ptr+at39 || memcmp(span39,s39_buf+at39,limit39-at39)){
        ++r39->skipped;return;
    }
    unsigned found39=cursor39<end39-6u;
    S38Row row39={1u,at39,limit39,1u,found39?cursor39-s39_va+6u:limit39,found39};
    s38_capture_note(&r39->cap,r39->seq,r39->seq,&row39);
    r39->scanned+=(uint64_t)(cursor39-start39)+found39;
    r39->hits+=found39;
    if(s39_mode==2)s38_shadow_note(&r39->shadow,r39->seq,r39->seq,&row39);
}
static void s39_leave(void)
{
    if(!s39_now)return;
    S39Run *r39=s39_now;
    S36Outer *o39=s36_cur();
    if(!o39 || o39->reentry_count || o39->abnormal_flags || o39->outer_seq!=r39->seq ||
       !r39->cap.valid || r39->cap.used+r39->skipped!=r39->attempts) ++s39_bad;
    else r39->completed=1;
    s39_now=NULL; s39_ptr=NULL;
}
static void s39_finish(void)
{
    if(!s39_mode)return;
    FILE *f=fopen("sdmc:/muramasa/b04-s39.csv","wx");
    FILE *g=fopen("sdmc:/muramasa/b04-s39-rows.csv","wx");
    int ok=f && g;
    if(ok){
        fputs("seq,epoch,size,digest,attempts,skipped,used,found,scanned,complete,plan,checked,missed,mismatched,invalidated\n",f);
        fputs("seq,kind,start,limit,context,stop,result\n",g);
        for(uint32_t i39=0;i39<s39_num;i39++){
            const S39Run *r39=&s39_log[i39];
            const S38Shadow *sh39=&r39->shadow;
            fprintf(f,"%u,%u,%u,",r39->seq,r39->epoch,r39->cap.size);
            for(unsigned j39=0;j39<32u;j39++)fprintf(f,"%02x",(unsigned)r39->cap.digest[j39]);
            fprintf(f,",%u,%u,%u,%u,%llu,%u,%u,%llu,%llu,%llu,%llu\n",
                    r39->attempts,r39->skipped,r39->cap.used,r39->hits,(unsigned long long)r39->scanned,
                    r39->completed,r39->plan,(unsigned long long)sh39->checked,(unsigned long long)sh39->missed,
                    (unsigned long long)sh39->mismatched,(unsigned long long)sh39->invalidated);
            if(!r39->completed)continue;
            for(uint32_t j39=0;j39<r39->cap.used;j39++){
                const S38Row *v39=r39->cap.rows+j39;
                fprintf(g,"%u,%u,%u,%u,%u,%u,%u\n",r39->seq,v39->kind,v39->start,v39->limit,
                        v39->context,v39->stop,v39->result);
            }
        }
    }
    if(f){if(ferror(f))ok=0;if(fclose(f))ok=0;}
    if(g){if(ferror(g))ok=0;if(fclose(g))ok=0;}
    char note39[192];
    snprintf(note39,sizeof(note39),"S39_END mode=%u sources=%u rejected=%u bad=%u io_ok=%d",
             s39_mode,s39_num,s39_reject,s39_bad,ok);
    b04_sw_evidence(note39);
}
