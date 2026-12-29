#include <errno.h>
/* Single foreground-owned reservation for a read-only archive. This does
 * not hand off a worker FILE, touch guest memory or insert into the live
 * lookup cache. Use the same descriptor from validation to normal adoption.
 * Thread-safe publication is inside the existing short RAM lock. */
#include "s15_pin.h"
static unsigned s15_mode;
static volatile uint32_t s15_raw,s15_kept,s15_hint,s15_valid_hint,s15_tries,s15_done,s15_started,s15_published,s15_used,
    s15_cleaned,s15_checked,s15_bad,s15_failed;
static volatile uint64_t s15_cost,s15_compare_bytes,s15_at;

static void s15_drop(FILE *f)
{
    if(!f)return;
    fclose(f);
    b04_p2_atomic_add(&s15_cleaned,1u);
}

static int s15_ok_locked(const S8Pending *p)
{
    return p->dir && p->stamp.st_size>0 &&
        s15_eligible(s8_closed,t27_ram_stop_get(),t27_source_generation_locked(p->key),
                     p->idx.entries && p->idx.slots && p->idx.count &&
                     p->idx.count<=p->idx.source_count &&
                     p->idx.source_count==npa_u32(p->header+17),
                     p->idx.source_count,p->size,(uint64_t)p->stamp.st_size,NPA_HEADER_BYTES,
                     p->stamp.st_mtime>0) && s15_path_ok(p->path);
}

/* Run at the end of an early foreground directory lookup. No NPA or
 * RAM lock across file system calls. Never spin or wait on staging.
 * No probing new paths, at most one extra read-only descriptor. */
static void s15_prime(void)
{
#ifdef __SWITCH__
    if(!s15_mode || !b04_t26_ld32(&s15_hint) || s10_mode!=S10_NATIVE || !(s8_mode&1u) || b04_m16_mode ||
       b04_t26_ld32(&s15_done) || !t27_npa_ram_enabled() ||
       !b04_t27_npa_cache_enabled())return;
    S8Pending *pick=NULL;
    char path[T27_NPA_PATH_MAX];
    struct stat accepted={0},fd={0};
    uint64_t key=0;
    t27_ram_acquire();
    if(!s8_closed && !b04_t26_ld32(&s15_done)){
        for(unsigned i=0;i<s8_pending_n;i++){
            S8Pending *p=s8_pending+i;
            if(s15_ok_locked(p) && (!pick || pick->idx.count<p->idx.count))pick=p;
        }
        b04_p2_atomic_add(&s15_tries,1u);
        if(pick || b04_t26_ld32(&s15_tries)>=256u)b04_t26_st32(&s15_done,1u);
        if(pick){
            memcpy(path,pick->path,sizeof path);
            key=pick->key;
            accepted=pick->stamp;
        }
    }
    t27_ram_release();
    if(!pick)return;
    int saved_errno=errno;
    uint64_t start=s10_now();
    b04_p2_atomic_add(&s15_started,1u);
    t08_add(&s15_at,start);
    FILE *f=fopen(path,"rb");
    if(f && !fstat(fileno(f),&fd) && s8_same(&accepted,&fd)){
        t27_ram_acquire();
        if(!pick->pin && pick->key==key && !strcmp(path,pick->path) &&
           s15_ok_locked(pick) && s8_same(&fd,&pick->stamp)){
            pick->pin_stamp=fd;
            pick->pin=f;
            f=NULL;
            b04_p2_atomic_add(&s15_published,1u);
        }
        t27_ram_release();
    }
    if(f)fclose(f);
    if(!b04_t26_ld32(&s15_published))b04_p2_atomic_add(&s15_failed,1u);
    t08_add(&s15_cost,s10_elapsed(start));
    errno=saved_errno;
#endif
}

/* Only verify mode does a second read. The normal demand descriptor,
 * S10 confirmation and original data continue to control the result. */
static void s15_verify(const S8Pending *p,int confirmed)
{
    if(!p->pin)return;
    int ok=0;
#ifdef __SWITCH__
    struct stat actual={0};
    if(confirmed && p->size && p->size<=S8_DIR_LIMIT &&
       s8_same(&p->pin_stamp,&p->stamp) && !fstat(fileno(p->pin),&actual) &&
       s8_same(&p->stamp,&actual)){
        size_t bytes=(size_t)p->size+NPA_HEADER_BYTES;
        uint8_t *buf=(uint8_t*)malloc(bytes);
        if(buf && npa_read_at(p->pin,0,buf,bytes)){
            t08_add(&s15_compare_bytes,bytes);
            ok=!memcmp(buf,p->header,NPA_HEADER_BYTES) &&
               !memcmp(buf+NPA_HEADER_BYTES,p->dir,p->size);
        }
        free(buf);
    }
#else
    (void)confirmed;
#endif
    b04_p2_atomic_add(&s15_checked,1u);
    if(!ok)b04_p2_atomic_add(&s15_bad,1u);
}

static void s15_finish(void)
{
    if(!s15_mode)return;
    char msg[320];
#define S15_U(name) ((unsigned)b04_t26_ld32(&s15_##name))
    snprintf(msg,sizeof msg,
        "S15_PIN mode=%u raw=%u kept=%u hint=%u valid=%u tries=%u started=%u published=%u used=%u closed=%u failed=%u checks=%u bad=%u bytes=%llu start_us=%llu cost_us=%llu",
        s15_mode,S15_U(raw),S15_U(kept),S15_U(hint),S15_U(valid_hint),S15_U(tries),S15_U(started),S15_U(published),S15_U(used),S15_U(cleaned),
        S15_U(failed),S15_U(checked),S15_U(bad),(unsigned long long)t08_add(&s15_compare_bytes,0),
        (unsigned long long)t08_add(&s15_at,0),(unsigned long long)t08_add(&s15_cost,0));
#undef S15_U
    b04_sw_evidence(msg);
}
