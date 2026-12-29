/* Stage 9. Only replace a prefix inside a single leaf. The last original
 * iteration writes all live flags, GPRs and (for uploads) MMX registers.
 * Verify runs the same prefix on private storage, then compares the real
 * guest loop, including the final block. No guest address survives a leaf. */
unsigned b04_s9_mode;
static volatile uint64_t s9_hit[2], s9_bytes[2], s9_skip[2], s9_check[2], s9_bad[2];

static void s9_init(void)
{
    s9_font_mode=t14_switch_mode("sdmc:/muramasa/b04-s9-font.txt","B04_S9_FONT");
    if(t14_switch_mode("sdmc:/muramasa/b04-s9-ready.txt","B04_S9_READY")==T14_ADD_NATIVE)
        s9_ready_limit=8u;
    b04_s9_mode=t14_switch_mode("sdmc:/muramasa/b04-s9.txt","B04_S9");
}

static int s9_safe(void)
{
    return b04_native_leaves_enabled && !b04_mem_bookkeeping &&
           !b04_pc_diag_active && !watch_active && !startupinfo_watch_active &&
           !obj_watch_on && !b04_slot_on;
}

static int s9_alias(const uint8_t *p,uint32_t n,const uint8_t *q,uint32_t m)
{
    uintptr_t a=(uintptr_t)p,b=(uintptr_t)q;
    return a<=b ? b-a<n : a-b<m;
}

static void s9_fill(uint8_t *out,uint32_t n)
{
    const uint32_t value=0xffff8000u;
    for(uint32_t i=0;i<n;i+=4u) memcpy(out+i,&value,4u);
}

static uint32_t s9_prefix(B04S9Trial *v,unsigned op,uint8_t *dst,
                          const uint8_t *src,uint32_t bytes,uint32_t tail)
{
    int test=b04_s9_mode==T14_ADD_VERIFY;
    uint32_t n=bytes-tail;
    uint8_t *out=dst;
    if(test){
        out=(uint8_t*)malloc(bytes);
        if(!out){t27_npa_add64(s9_skip+op,1);return 0;}
        v->trial=out;
        v->actual=dst;
        v->bytes=bytes;
    }
    if(!op) memcpy(out,src,n);
    else s9_fill(out,n);
    if(test){
        if(!op) memcpy(out+n,src+n,tail);
        else s9_fill(out+n,tail);
    }
    t27_npa_add64(s9_hit+op,1);
    t27_npa_add64(s9_bytes+op,n);
    return test ? 0u : n;
}

uint32_t b04_s9_upload(B04S9Trial *v,uint32_t dst,uint32_t src,uint32_t blocks)
{
    /* 0x4400FD loads eight MMX registers before ANY of its eight stores.
     * Neither memcpy nor memmove models overlapping successive blocks. */
    v->trial=NULL;
    if(s9_safe() && blocks>=2u && blocks<=4096u && dst && src){
        uint32_t len=blocks*64u;
        if(src<=UINT32_MAX-len && dst<=UINT32_MAX-len &&
           !s8_span_overlap(src,len,dst,len)){
            const uint8_t *in=s8_row_ptr(src,len,0);
            uint8_t *out=s8_row_ptr(dst,len,1);
            if(in && out && !s9_alias(in,len,out,len)){
                v->a=src+len;
                v->b=dst+len;
                return s9_prefix(v,0,out,in,len,64u);
            }
        }
    }
    t27_npa_add64(s9_skip,1);
    return 0;
}

uint32_t b04_s9_action(B04S9Trial *v,uint32_t obj)
{
    /* 0x44DC70 reloads [esi+0xA6C] for every scalar store. Reject any
     * overlap with that pointer, even through another mapping. */
    const uint32_t len=0x2ee00u;
    v->trial=NULL;
    if(s9_safe() && obj && obj<=UINT32_MAX-0xa70u){
        uint32_t field=obj+0xa6cu;
        const uint8_t *p=s8_row_ptr(field,4u,0);
        if(p){
            uint32_t addr;
            memcpy(&addr,p,4u);
            if(addr && addr<=UINT32_MAX-len && !s8_span_overlap(addr,len,field,4u)){
                uint8_t *out=t08_heap_span(addr,len,NULL);
                if(out && !s9_alias(out,len,p,4u)){
                    v->a=addr;
                    v->b=addr;
                    return s9_prefix(v,1,out,NULL,len,48u);
                }
            }
        }
    }
    t27_npa_add64(s9_skip+1,1);
    return 0;
}

void b04_s9_check(B04S9Trial *v,unsigned op,uint32_t count,uint32_t a,uint32_t b)
{
    if(!v->trial)return;
    t27_npa_add64(s9_check+op,1);
    if(count!=(op?0x2ee00u:0u) || a!=v->a || b!=v->b ||
       memcmp(v->trial,v->actual,v->bytes)) t27_npa_add64(s9_bad+op,1);
    free(v->trial);
    v->trial=NULL;
}

static void s9_end(void)
{
    if(s9_font_mode || s9_ready_limit!=4u){
        char msg[156];
        snprintf(msg,sizeof msg,"S9_QUERY mode=%u eligible=%u checked=%u bad=%u slots=%u",
            s9_font_mode,b04_p2_atomic_add(&s9_queries,0u),
            b04_p2_atomic_add(&s9_query_checks,0u),b04_p2_atomic_add(&s9_query_bad,0u),
            s9_ready_limit);
        b04_sw_evidence(msg);
    }
    if(!b04_s9_mode)return;
    for(unsigned i=0;i<2;i++){
        char msg[196];
        snprintf(msg,sizeof msg,"S9_BULK op=%u mode=%u hit=%llu bytes=%llu skipped=%llu checked=%llu bad=%llu",
                 i,b04_s9_mode,(unsigned long long)t27_npa_ld64(s9_hit+i),
                 (unsigned long long)t27_npa_ld64(s9_bytes+i),
                 (unsigned long long)t27_npa_ld64(s9_skip+i),
                 (unsigned long long)t27_npa_ld64(s9_check+i),
                 (unsigned long long)t27_npa_ld64(s9_bad+i));
        b04_sw_evidence(msg);
    }
}
