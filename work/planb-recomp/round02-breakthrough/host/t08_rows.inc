/* Both geometry walkers access the same four 576-entry fixed-point arrays,
 * dirty flags and clip-list layout. Resolve the live allocation once per
 * walk. Keep reading descriptors in order, including the second execution
 * walk: a prior draw may have changed their contents. No cached pixels. */
typedef struct {
    uint8_t *table, *clip, *dst;
    uint32_t dst_len;
    int verify;
} T08Rows;
static volatile uint32_t t08_table_walks, t08_table_bad, t08_dst_checks;

static uint8_t *t08_heap_span(uint32_t va, uint32_t n, uint32_t *remaining)
{
    if (!n || va < B04_GUEST_HEAP_BASE ||
        va-B04_GUEST_HEAP_BASE >= B04_GUEST_HEAP_SIZE ||
        n > B04_GUEST_HEAP_SIZE-(va-B04_GUEST_HEAP_BASE)) return NULL;
    GuestHeapAlloc *a=find_alloc_by_guest(va,n);
    if (!a || !a->active || !a->native_ptr) return NULL;
    uint32_t off=va-a->guest_va;
    if (off>=a->guest_size || n>a->guest_size-off) return NULL;
    if (remaining) *remaining=a->guest_size-off;
#if defined(__SWITCH__) && defined(B04_GPU)
    b04_t15_check_span_va(va,n,T15_SYNC_BLIT_SPAN);
#endif
    T14_TOUCH(va,n,(uint8_t *)a->native_ptr+off,T14_SPAN);
    return (uint8_t *)a->native_ptr+off;
}

static T08Rows t08_rows_open(const B04BlitHead *h)
{
    T08Rows m={0};
    if (!(b04_t08_flags & T08_ROWS) || b04_mem_bookkeeping || b04_pc_diag_active ||
        watch_active || startupinfo_watch_active || h->trace || h->maxh<0 ||
        h->rowE > 576u || h->rowE <= (uint32_t)h->maxh ||
        h->Pb!=h->T+0x36f4u || h->Qb!=h->T+0x3ff4u ||
        h->Rb!=h->T+0x48f4u || h->Sb!=h->T+0x51f4u) return m;
    m.verify=!!(b04_t08_flags&T08_VERIFY);
    m.table=t08_heap_span(h->T,0x51f4u+h->rowE*4u,NULL);
    if (h->descBbase) m.clip=t08_heap_span(h->descBbase,h->rowE*20u,NULL);
    m.dst=t08_heap_span(h->rowbase,1u,&m.dst_len);
    if (m.verify && m.table) b04_p2_atomic_add(&t08_table_walks,1);
    return m;
}

static B04_ALWAYS_INLINE uint16_t t08_clip16(const uint8_t *p,uint32_t base,
                                             uint32_t va,int verify)
{
    if (!p) return b04_read16(va);
    uint16_t v;
    memcpy(&v,p+(va-base),sizeof(v));
    if (!verify) return v;
    uint16_t old=b04_read16(va);
    if (v!=old) b04_p2_atomic_add(&t08_table_bad,1);
    return old;
}

static B04_ALWAYS_INLINE uint32_t t08_row32(const T08Rows *m,uint32_t base,uint32_t va)
{
    if (!m->table) return b04_read32(va);
    uint32_t v;
    memcpy(&v,m->table+(va-base),sizeof(v));
    if (!m->verify) return v;
    uint32_t old=b04_read32(va);
    if (v!=old) b04_p2_atomic_add(&t08_table_bad,1);
    return old;
}

static B04_ALWAYS_INLINE int t08_dest(const T08Rows *m,uint32_t base,
                                     uint32_t va,uint32_t bytes,uint8_t **out)
{
    uint32_t off=va-base;
    if (!m->dst || off>=m->dst_len || bytes>m->dst_len-off || b04_mem_bookkeeping)
        return b04_blit_span(va,bytes,out);
    if (m->verify) {
        int ok=b04_blit_span(va,bytes,out);
        b04_p2_atomic_add(&t08_dst_checks,1);
        if (!ok || *out!=m->dst+off) b04_p2_atomic_add(&t08_table_bad,1);
        return ok;
    }
    *out=m->dst+off;
    return 1;
}
