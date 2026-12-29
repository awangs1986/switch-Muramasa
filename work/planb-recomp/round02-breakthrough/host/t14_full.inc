static uint32_t t08_word(const uint8_t *p);
/* CPU-only full-frame dry run. The general walker spends time resolving a
 * source page, revalidating the same allocation and building a GPU descriptor
 * on every row. Borrow the allocation only for the current call. Re-read
 * every dirty bit, edge, phase and page entry. Failures never publish a
 * partially valid draw or write to the Guest.
 *
 * The execution walk remains unchanged in bands_check; it reads the live
 * descriptors and renders the original path for a full BGRA comparison.
 * T11 rejects canvas/descriptor overlap before entering this helper. */
typedef struct {
    const uint8_t *ptr;
    uint32_t va, size;
} T14Span;
static B04_ALWAYS_INLINE const uint8_t *t14_span(T14Span *v,uint32_t va,uint32_t n)
{
    uint32_t off=va-v->va;
    if (off<v->size && n<=v->size-off) return v->ptr+off;
    uint32_t room;
    const uint8_t *p=t08_heap_span(va,n,&room);
    if (!p) return NULL;
    v->va=va; v->size=room; v->ptr=p;
    return p;
}
static unsigned t14_full_reason[8],t14_full_checks;
static uint64_t t14_full_ticks;
static unsigned t14_pair_hits[2];
static unsigned t14_try_full(const B04BlitHead *h,unsigned kind,
                             const T08Rows *m,uint32_t *lo,uint32_t *hi)
{
    T11Draw *d=&t11.draw;
    if (!m->table || !m->dst || !t11.table || (h->descBbase && !m->clip) ||
        h->cx0 || h->xend!=GW*4u || h->maxh || h->rowE!=GH ||
        m->dst!=d->canvas || b04_blit_diff_enabled!=0 || h->trace) return 1;
    unsigned solid=h->flags==5u, alpha=!!(h->flags&0x100u);
    unsigned pair=kind>=3u;
    if (pair && (!alpha || b04_b52_diff_enabled!=0 || b04_b52_why_on>0)) return 1;
    unsigned extra=pair || kind==B04_BLIT_C2?0u:solid?64u:8u;
    unsigned negative=0;
    if (m->dst_len<T11_FRAME_BYTES+extra || d->va>UINT32_MAX-T11_FRAME_BYTES-extra)
        return 2;
    uint32_t color=0,color2=0;
    if (solid) {
        if (kind!=B04_BLIT_A2 || !t11_disjoint(t11.table,4u)) return 3;
        uint32_t va=t08_word(t11.table);
        const uint8_t *p=t08_heap_span(va,8u,NULL);
        if (!p || !t11_disjoint(p,8u)) return 3;
        color=t08_word(p); color2=t08_word(p+4u);
    }
    T14Span view={0};
    const uint8_t *table=m->table;
    for (unsigned y=0;y<GH;++y) {
        const uint8_t *edge=table+0xf4u+20u*y;
        int32_t left=t13_i16(edge);
        if (left>0 || t13_i16(edge+2)<(int32_t)GW ||
            !t08_word(table+0x2df4u+4u*y)) return 4;
        if (m->clip && (t13_i16(m->clip+20u*y)>0 || t13_i16(m->clip+20u*y+2u)<(int32_t)GW))
            return 4;
        uint32_t p=t08_word(table+0x36f4u+4u*y);
        uint32_t q=t08_word(table+0x3ff4u+4u*y);
        uint32_t step=t08_word(table+0x48f4u+4u*y);
        if (t08_word(table+0x51f4u+4u*y)) return 5;
        if (pair && left<0) {
            /* Preserve the B52 signed phase rule including INT16_MIN.
             * The first negative row initializes the existing selector. */
            if (b04_b52_negphase_on!=1) return 4;
            p+=b04_b52_neg_advance(left,step);
            ++negative;
        } else p+=(uint32_t)(-left)*step;
        B04BlitRow *r=&bands->cf[y];
        r->pa=alpha; r->F=h->F;
        r->n=kind==B04_BLIT_C2?GW:GW*4u;
        r->P=p; r->Q=q; r->R=step; r->S=0;
        r->tbl=h->tbl; r->page=0; r->sbase=r->src=NULL;
        r->dst=m->dst+y*GW*4u;
        r->color=color; r->color2=color2;
        if (solid) {
            r->variant=B04_BV_SOLID;
            continue;
        }
        uint32_t idx=(q>>16)*4u;
        if (idx>t11.table_n-4u || !t11_disjoint(t11.table+idx,4u)) return 6;
        uint32_t page=t08_word(t11.table+idx);
        if (!page) return 6;
        uint32_t first=p>>16;
        if (step==65536u) {
            if (page>UINT32_MAX-first*4u) return 6;
            const uint8_t *src=t14_span(&view,page+first*4u,GW*4u+extra);
            if (!src || !t11_disjoint(src,GW*4u)) return 7;
            r->src=src;
            r->variant=B04_BV_LINEAR;
        } else {
            int64_t end=(int64_t)p+(int64_t)(int32_t)step*(GW-1u);
            if (end<0 || end>UINT32_MAX) return 6;
            uint32_t last=(uint32_t)end>>16;
            uint32_t a=first<last?first:last,b=first<last?last:first;
            if (b>0xfffcu || b-a>=T11_STRIDE || page>UINT32_MAX-b*4u-3u) return 6;
            const uint8_t *base=t14_span(&view,page,(b+1u)*4u);
            if (!base || !t11_disjoint(base+a*4u,(b-a+1u)*4u)) return 7;
            r->variant=B04_BV_PAGE; r->page=page; r->sbase=base;
        }
        if (pair) {
            /* 421BD0 / D2 alpha variants have exactly two pixels per pair
             * and no overrun at width GW. Dynamic S and 422 stay generic. */
            B04B52Row *b=&bands->b52[y];
            b->kind=kind-3u;
            b->variant=step==65536u?B04_B52_V_LIN_A:B04_B52_V_PAGE_A;
            b->groups=GW/2u; b->tail=0u;
            b->P=p; b->Q=q; b->R=step; b->S=0u; b->F=h->F;
            b->tbl=h->tbl; b->page=r->page; b->page2=0u;
            b->sbase=r->sbase; b->src=r->src; b->dst=r->dst;
            b->color=b->color2=0u;
        }
    }
    for (unsigned y=0;y<GH;++y) {
        GpuRow *cmd=&d->rows[y].cmd;
        cmd->x=0; cmd->mode=1u; cmd->count=GW;
    }
    d->pixels=GW*GH; d->touched=GH;
    *lo=d->va; *hi=d->va+T11_FRAME_BYTES+extra;
    if (pair) {
        ++t14_pair_hits[kind-3u];
        b04_b52_negphase+=negative;
        return 0;
    }
    b04_blit_rows_done[kind]+=GH;
    b04_blit_pixels_done[kind]+=GW*GH;
    b04_blit_dbg[kind][0]+=GH; b04_blit_dbg[kind][6]+=GH;
    unsigned n=kind==B04_BLIT_C2?GW:GW*4u;
    if (b04_blit_nzmax<n) b04_blit_nzmax=n;
    return 0;
}
static int t14_full(const B04BlitHead *h,unsigned kind,const T08Rows *m,uint32_t *lo,uint32_t *hi)
{
    if (!t11_ours() || !t11.active || !t11.prebound || !bands ||
        t11.draw.kind!=kind || !t14_cpu() || kind>=5u) return 0;
    uint64_t begin=armGetSystemTick();
    unsigned reason=t14_try_full(h,kind,m,lo,hi);
    ++t14_full_reason[reason];
    if (!reason) {
        t14_full_ticks+=armGetSystemTick()-begin;
        t14_full_checks+=b04_t11_mode==T11_BANDS_VERIFY;
        return 1;
    }
    return 0;
}
static void t14_full_report(void)
{
    char line[256];
    unsigned *n=t14_full_reason;
    snprintf(line,sizeof(line),"T14_FULL calls=%u check_mode=%u plan_us=%llu fade=%u d2=%u "
             "skip=shape:%u,dst:%u,solid:%u,edge:%u,dynamic:%u,table:%u,source:%u",
             n[0],t14_full_checks,(unsigned long long)t11_us(t14_full_ticks),
             t14_pair_hits[0],t14_pair_hits[1],
             n[1],n[2],n[3],n[4],n[5],n[6],n[7]);
    b04_sw_evidence(line);
}
