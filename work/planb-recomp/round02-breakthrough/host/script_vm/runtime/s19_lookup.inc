#include "s19_tables.h"
#ifdef __SWITCH__
#include "../../s24_window.h"
#include "s24_stream.h"
#endif
static unsigned s19_mode,s19_count_mode,s19_trace,s21_mode,s21_trace;
typedef struct {
    volatile uint32_t calls,checked,bad;
    volatile uint64_t visited,fast,orig;
} S19Find;
static S19Find s19_nl,s19_arr,s21_nl;
#ifdef __SWITCH__
static volatile uint32_t s24_stream_checks,s24_stream_bad;
static volatile uint32_t s24_after_boot,s24_entered,s24_before_boot;
static void s24_summary(void)
{
    if(!s24_boot_req && !s24_stream_req)return;
    char buf[240];
    S19Find *p=s24_boot_req?&s21_nl:&s19_nl;
    snprintf(buf,sizeof buf,
        "S24_RUN boot=%u stream=%u conflict=%u calls=%u checked=%u bad=%u visited=%llu",
        s24_boot_req,s24_stream_req,s24_conflict,b04_t26_ld32(&p->calls),
        b04_t26_ld32(s24_boot_req?&p->checked:&s24_stream_checks),
        b04_t26_ld32(s24_boot_req?&p->bad:&s24_stream_bad),
        (unsigned long long)t08_add(&p->visited,0));
    b04_sw_evidence(buf);
    if(s24_boot_req){
        snprintf(buf,sizeof buf,"S24_WINDOW state=%u first=%llu last=%llu outside=%u entered=%u before=%u",
            s24_state(&s24_window),
            (unsigned long long)__atomic_load_n(&s24_window.first,__ATOMIC_ACQUIRE),
            (unsigned long long)__atomic_load_n(&s24_window.last,__ATOMIC_ACQUIRE),
            b04_t26_ld32(&s24_after_boot),b04_t26_ld32(&s24_entered),b04_t26_ld32(&s24_before_boot));
        b04_sw_evidence(buf);
    }
}
#endif

static void s19_start(void)
{
    s21_mode=t14_switch_mode("sdmc:/muramasa/b04-s21.txt","B04_S21");
    s21_trace=t14_switch_mode("sdmc:/muramasa/b04-s21-profile.txt","B04_S21_PROFILE");
    s19_mode=t14_switch_mode("sdmc:/muramasa/b04-s19.txt","B04_S19");
    s19_count_mode=t14_switch_mode("sdmc:/muramasa/b04-s19-count.txt","B04_S19_COUNT");
    s19_trace=t14_switch_mode("sdmc:/muramasa/b04-s19-profile.txt","B04_S19_PROFILE");
#ifdef __SWITCH__
    s24_boot_req=t14_switch_mode("sdmc:/muramasa/b04-s24-boot.txt",NULL);
    s24_stream_req=t14_switch_mode("sdmc:/muramasa/b04-s24-stream.txt",NULL);
    s24_conflict=(s24_boot_req && (s21_mode || s24_stream_req)) ||
        (s24_stream_req && (s19_mode!=1u || s21_mode)) ||
        s24_boot_req>2u || s24_stream_req>2u;
    if(s24_boot_req && !s24_conflict)
        __atomic_store_n(&s24_window.state,S24_ARMED,__ATOMIC_RELEASE);
#endif
}
static inline uint64_t s19_now(void)
{
    return ((s19_trace && b04_thread_id==4) || (s21_trace && b04_thread_id==3))?b04_p2_now_us():0;
}
static void s19_end(uint64_t start,volatile uint64_t *us)
{
    if(start)t08_add(us,b04_p2_now_us()-start);
}

static const uint8_t *s19_span(unsigned mode,uint32_t base,uint32_t count)
{
    if(!mode || !base || !s9_safe() ||
       (count!=T39_NL_HASH_COUNT && count!=T39_NL_DOLLAR_COUNT))return NULL;
    uint32_t size=count*T39_NL_RECORD_STRIDE;
    if(base>UINT32_MAX-size)return NULL;
    const uint8_t *table=t14_heap_known(base,size);
    if(!table || !b04_range_name(base,size,NULL) || b04_mem8_ptr(base)!=table)return NULL;
    return table;
}

static int s19_scalar_impl(const T39NlMemory *mem,uint32_t va,uint32_t count,
                             const uint8_t *path,uint32_t len,T39NlResult *out)
{
    unsigned mode=b04_thread_id==3?s21_mode:(b04_thread_id==4?s19_mode:0);
#ifdef __SWITCH__
    if(b04_thread_id==3 && s24_boot_req && !s24_conflict){
        if(s24_allowed(&s24_window)){mode=s24_boot_req;b04_p2_atomic_add(&s24_entered,1u);}
        else if(s24_state(&s24_window)==S24_ARMED)b04_p2_atomic_add(&s24_before_boot,1u);
        else b04_p2_atomic_add(&s24_after_boot,1u);
    }
#endif
    S19Find *stats=b04_thread_id==3?&s21_nl:&s19_nl;
    const uint8_t *table=s19_span(mode,va,count);
    if(!table || !path || !len || len>=T39_NL_PATH_CAP || memchr(path,0,len))
        return t39_nl_lookup_table(mem,va,count,path,len,NULL,out);
    T39NlResult a;
    uint64_t start=s19_now();
    int hit;
#ifdef __SWITCH__
    if(b04_thread_id==4 && s24_stream_req && !s24_conflict){
        if(s24_stream_req==1u){
            hit=s24_stream_lookup(table,va,count,path,len,&a);
        }else{
            /* Shadow only. Preserve the current S19 result, even on mismatch. */
            T39NlResult shadow;
            hit=s19_lookup(table,va,count,path,len,&a);
            int candidate=s24_stream_lookup(table,va,count,path,len,&shadow);
            b04_p2_atomic_add(&s24_stream_checks,1u);
            if(hit!=candidate || !s24_same(&a,&shadow))
                b04_p2_atomic_add(&s24_stream_bad,1u);
        }
    }else
#endif
    {
        hit=s19_lookup(table,va,count,path,len,&a);
    }
    s19_end(start,&stats->fast);
    b04_p2_atomic_add(&stats->calls,1);
    t08_add(&stats->visited,a.entries_scanned);
    if(mode==1u){*out=a;return hit;}
    start=s19_now();
    int orig=t39_nl_lookup_table(mem,va,count,path,len,NULL,out);
    s19_end(start,&stats->orig);
    b04_p2_atomic_add(&stats->checked,1);
    if(orig!=hit || a.status!=out->status || a.found!=out->found ||
       a.record_va!=out->record_va || a.record_index!=out->record_index ||
       a.hash!=out->hash || a.entries_scanned!=out->entries_scanned ||
       a.hash_matches!=out->hash_matches)b04_p2_atomic_add(&stats->bad,1);
    return orig;
}

static int s19_scalar_lookup(const T39NlMemory *mem,uint32_t va,uint32_t count,
                             const uint8_t *path,uint32_t len,T39NlResult *out)
{
    S16Span span=s23_begin();
    int rc=s19_scalar_impl(mem,va,count,path,len,out);
    s23_end(span,0x21u,0x462600u);
    return rc;
}
static void s21_finish(void)
{
#ifdef __SWITCH__
    s24_summary();
#endif
    if(!s21_trace && !s21_mode)return;
    char msg[202];
    snprintf(msg,sizeof msg,"S21_LOOK mode=%u calls=%u visited=%llu checked=%u bad=%u original=%llu fast=%llu",
        s21_mode,b04_t26_ld32(&s21_nl.calls),(unsigned long long)t08_add(&s21_nl.visited,0),
        b04_t26_ld32(&s21_nl.checked),b04_t26_ld32(&s21_nl.bad),
        (unsigned long long)t08_add(&s21_nl.orig,0),(unsigned long long)t08_add(&s21_nl.fast,0));
    b04_sw_evidence(msg);
#ifdef __SWITCH__
    if(s21_trace){
        snprintf(msg,sizeof msg,"S21_CLOCK shared=%u",
                 (unsigned)(timeGetSharedmemAddr()!=NULL));
        b04_sw_evidence(msg);
    }
#endif
}
