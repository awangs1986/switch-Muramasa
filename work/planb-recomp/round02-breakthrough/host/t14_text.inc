/* Limit the optional replacement to the DBCS search loop after the
 * original locale binding and BOTH length calls. The original instructions
 * still own parameter checks, cleanup, the locale flag and every return. */
unsigned b04_t14_text;
static volatile uint32_t t14_text_hits,t14_text_found,t14_text_refused;
static volatile uint32_t t14_text_checked,t14_text_bad,t14_text_prefix,t14_text_keys;
static volatile uint32_t t14_text_rec,t14_text_rec_checks,t14_text_rec_bad;
static volatile uint64_t t14_text_visits,t14_text_rec_skipped;

typedef struct {
    uint32_t bp,out_esp,out_eax,out_esi,out_edi,ret;
    uint8_t *scratch;
    T14Search value;
} T14SearchCheck;
static T14SearchCheck t14_expected_find[B04_LIVE_MAX];

static const uint8_t *t14_find_range(uint32_t va,uint32_t width,const uint8_t *local)
{
    if (!va || !width || va>UINT32_MAX-(width-1u)) return NULL;
    const uint8_t *src=t14_heap_known(va,width);
    if (!src) {
        if (b04_blit_src_avail(va)<width) return NULL;
        src=b04_mem8_ptr(va);
    }
    /* The sole modified byte must not affect even an aliased source. */
    if (!src || (uintptr_t)local-(uintptr_t)src<width) return NULL;
    return src;
}
static int t14_try_find(uint32_t bp)
{
    unsigned t=(unsigned)b04_thread_id;
    if (!t || t>=B04_LIVE_MAX || !t13_fast_ok() || obj_watch_on || g_pc ||
        g_ebx || bp<36u || bp>UINT32_MAX-15u || b04_p2_atomic_add(&t14_text_bad,0))
        return 0;
    T08Stack *stack=&t08_stacks[t];
    uint32_t off=bp-20u-stack->va;
    if (!stack->ptr || stack->size<36u || off>stack->size-36u) return 0;
    uint8_t *frame=stack->ptr+off;
    uint32_t key=t08_word(frame+32u),base=g_edi,table=t08_word(frame);
    uint32_t delta=t08_word(frame+12u);
    uint32_t m=base-delta,n=g_eax-delta;
    if (!base || !key || !table || base!=t08_word(frame+28u) || g_esi!=base-key ||
        !m || m>n || m>1024u || n>262144u || table>UINT32_MAX-0x11cu) return 0;
    uint8_t *local=frame+19u;
    const uint8_t *s=t14_find_range(key,m+1u,local);
    const uint8_t *h=t14_find_range(base,n+1u,local);
    const uint8_t *classes=t14_find_range(table+0x1du,256u,local);
    if (!s || !h || !classes || h[n] || s[m] || memchr(s,0,m) || memchr(h,0,n))
        return 0;
    T14Search result=t14_search_bytes(h,n,s,m,classes,key,table,g_edx);
    b04_p2_atomic_add(&t14_text_hits,1u);
    t08_add(&t14_text_visits,result.delta);
    if (result.found) b04_p2_atomic_add(&t14_text_found,1u);
    if (b04_t14_text==T14_ADD_VERIFY) {
        T14SearchCheck *p=&t14_expected_find[t];
        if (p->scratch) {b04_p2_atomic_add(&t14_text_bad,1u);return -1;}
        p->bp=bp;p->out_esp=g_esp;p->out_eax=g_eax;p->out_esi=g_esi+result.delta;
        p->out_edi=base+result.delta;p->ret=g_expected_ret;
        p->scratch=local;p->value=result;
        return -1;
    }
    g_ecx=result.out_ecx;g_edx=result.out_edx;
    g_edi=base+result.delta;
    g_esi+=result.delta;
    *local=result.last;
    return result.found?2:1;
}

int b04_t14_find_start(uint32_t bp)
{
    int path=t14_try_find(bp);
    if (!path) b04_p2_atomic_add(&t14_text_refused,1u);
    return path>0?path:0;
}

void b04_t14_find_finish(uint32_t bp,unsigned hit)
{
    unsigned t=(unsigned)b04_thread_id;
    if (t>=B04_LIVE_MAX) return;
    T14SearchCheck *p=&t14_expected_find[t];
    if (!p->scratch) return;
    if (p->bp!=bp || p->out_esp!=g_esp || p->out_eax!=g_eax || g_ebx || g_pc ||
        p->out_esi!=g_esi || p->out_edi!=g_edi || p->ret!=g_expected_ret ||
        p->value.out_ecx!=g_ecx || p->value.out_edx!=g_edx ||
        p->value.last!=*p->scratch || p->value.found!=hit)
        b04_p2_atomic_add(&t14_text_bad,1u);
    p->scratch=NULL;
    b04_p2_atomic_add(&t14_text_checked,1u);
}
static void t14_text_report(void)
{
    if (!b04_t14_text) return;
    char line[320];
#define T14_TX(v) b04_p2_atomic_add(&t14_text_##v,0)
    snprintf(line,sizeof(line),"T14_TEXT mode=%u scans=%u found=%u advanced=%llu decline=%u checked=%u "
             "bad=%u prefix=%u keys=%u rec=%u skipped=%llu rec_checked=%u rec_bad=%u",
             b04_t14_text,T14_TX(hits),T14_TX(found),
             (unsigned long long)t08_add(&t14_text_visits,0),T14_TX(refused),T14_TX(checked),
             T14_TX(bad),T14_TX(prefix),T14_TX(keys),T14_TX(rec),
             (unsigned long long)t08_add(&t14_text_rec_skipped,0),T14_TX(rec_checks),T14_TX(rec_bad));
#undef T14_TX
    t08_emit(line);
}

static void t14_clear_find(unsigned tid)
{
    if (tid<B04_LIVE_MAX) t14_expected_find[tid].scratch=NULL;
}
