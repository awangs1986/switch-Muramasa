/* Save existence probes (e.g. 46E650) use FindFirstFileA with a concrete
 * path. The exact branch of b04_ff_collect emits at most one entry.
 * Keep real stat calls, handle allocation/order, miss classification, and
 * metadata. No remembered names, file contents or existence decisions. */
static unsigned s26_mode;
static volatile uint32_t s26_exact,s26_hit,s26_worker,s26_wild,s26_checked,s26_bad;

static uint32_t s26_capacity(const char *host,int *exact)
{
    *exact=0;
    if(!s26_mode)return B04_FF_MAX_ENTRIES;
    if(b04_ff_has_wildcard(host)){
        b04_p2_atomic_add(&s26_wild,1u);
        return B04_FF_MAX_ENTRIES;
    }
    *exact=1;
    return s26_mode==1u?1u:B04_FF_MAX_ENTRIES;
}

static void s26_observe(const B04FindEntry *entries,uint32_t count,int ok)
{
    b04_p2_atomic_add(&s26_exact,1u);
    if(ok && count)b04_p2_atomic_add(&s26_hit,1u);
    if(b04_thread_id==4)b04_p2_atomic_add(&s26_worker,1u);
    if(s26_mode==2u){
        /* Verify capacity on the actual call without issuing a second
         * filesystem query against a possibly changing save directory. */
        static const unsigned char zero[sizeof(B04FindEntry)]={0};
        int bad=count>1u || (!!ok!=(count==1u));
        for(uint32_t i=1;!bad && i<B04_FF_MAX_ENTRIES;i++)
            if(memcmp(&entries[i],zero,sizeof zero))bad=1;
        if(bad)b04_p2_atomic_add(&s26_bad,1u);
        b04_p2_atomic_add(&s26_checked,1u);
    }
}

static void s26_finish(void)
{
    if(!s26_mode)return;
    char line[208];
    snprintf(line,sizeof line,"S26_FIND mode=%u exact=%u hits=%u worker=%u wild=%u checked=%u bad=%u stride=%u slots=%u",
        s26_mode,(unsigned)b04_t26_ld32(&s26_exact),(unsigned)b04_t26_ld32(&s26_hit),
        (unsigned)b04_t26_ld32(&s26_worker),(unsigned)b04_t26_ld32(&s26_wild),
        (unsigned)b04_t26_ld32(&s26_checked),(unsigned)b04_t26_ld32(&s26_bad),
        (unsigned)sizeof(B04FindEntry),B04_FF_MAX_ENTRIES);
#ifdef __SWITCH__
    b04_sw_evidence(line);
#else
    fprintf(stderr,"%s\n",line);
#endif
}
