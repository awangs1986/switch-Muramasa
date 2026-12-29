/* A fixed 16.16 map often expands a narrow source onto an entire canvas.
 * Build one byte permutation per output quad. Each 16-byte source load
 * stays inside the inclusive endpoints already checked by t11_source or
 * t14_try_full; the last few quads slide the load back into that span.
 * Decline if the phase changes from row to row. */
typedef struct {
    uint8x16_t lanes[GW/4];
    uint32_t offsets[GW/4],width,valid;
    uint64_t pixels[5];
    unsigned skip[6];
} T14Shuffle;
static T14Shuffle t14_shuffle;
static unsigned t14_permute(const T11Draw *d)
{
    T14Shuffle *m=&t14_shuffle;
    const unsigned k=d->kind;
    const bool tint=k==4u;
    if (k>=3u && !tint) return 1;
    unsigned y=0;
    while (y<GH && !d->rows[y].cmd.mode) ++y;
    if (y==GH) return 1;
    unsigned n=d->rows[y].cmd.count;
    if ((n&3u) || n<32u || n>GW) return 1;
    uint32_t p,step;
    if (tint) {
        const B04B52Row *r=&bands->b52[y];
        if (r->variant!=B04_B52_V_PAGE_A || !t14_d2_quad_ok(r,n)) return 1;
        p=r->P; step=r->R;
    } else {
        const B04BlitRow *r=&bands->cf[y];
        if (r->variant!=B04_BV_PAGE || !r->sbase) return 1;
        p=r->P; step=r->R;
    }
    if (!step || step>=65536u) return 2;
    uint64_t last=(uint64_t)p+(n-1u)*(uint64_t)step;
    if (last>UINT32_MAX || (last>>16)<(p>>16)+3u) return 3;
    unsigned max_base=(unsigned)(last>>16)-3u;
    for (;y<GH;++y) {
        const GpuRow *op=&d->rows[y].cmd;
        if (!op->mode) continue;
        if (op->count!=n) return 4;
        if (tint) {
            const B04B52Row *r=&bands->b52[y];
            if (r->variant!=B04_B52_V_PAGE_A || !t14_d2_quad_ok(r,n) ||
                r->P!=p || r->R!=step) return 5;
        } else {
            const B04BlitRow *r=&bands->cf[y];
            if (r->variant!=B04_BV_PAGE || !r->sbase || r->P!=p || r->R!=step) return 5;
        }
    }
    m->width=n;
    for (unsigned i=0;i<n/4u;++i) {
        unsigned base=p>>16;
        if (base>max_base) base=max_base;
        uint32_t lane[4];
        for (unsigned v=0;v<4u;++v) {
            uint32_t delta=(p>>16)-base;
            if (delta>3u) return 3;
            lane[v]=0x03020100u+delta*0x04040404u;
            p+=step;
        }
        m->offsets[i]=base*4u;
        m->lanes[i]=vreinterpretq_u8_u32(vld1q_u32(lane));
    }
    m->pixels[k]+=d->pixels;
    m->valid=1;
    return 0;
}

static B04_ALWAYS_INLINE uint8x16_t t14_sample_quad(const T14Shuffle *m,const uint8_t *p,unsigned i)
{
    return vqtbl1q_u8(vld1q_u8(p+m->offsets[i]),m->lanes[i]);
}
static B04_ALWAYS_INLINE void t14_mix_quads(unsigned kind,uint8_t *dst,const uint8_t *page,uint32_t f,unsigned pa)
{
    const T14Shuffle *m=&t14_shuffle;
    uint16x8_t wl=vdupq_n_u16(f),wh=wl;
    unsigned count=m->width/4u;
    for (unsigned i=0;i<count;++i) {
        uint8x16_t s=t14_sample_quad(m,page,i);
        if (kind==4u) t14_d2_quad(dst,s,f);
        else {
            uint8x16_t d=vld1q_u8(dst);
            if (pa) b04_blit_neon_walpha(&wl,&wh,s,f);
            if (kind==B04_BLIT_A2) d=b04_blit_neon_add(d,s,wl,wh);
            else if (kind==B04_BLIT_C2) d=b04_blit_neon_c2(d,s,wl,wh);
            else d=b04_blit_neon_blend(d,s,wl,wh);
            vst1q_u8(dst,d);
        }
        dst+=16u;
    }
}
static void t14_shuffle_row(unsigned k,uint8_t *dst,unsigned y)
{
    const B04BlitRow *r=&bands->cf[y];
    if (k==B04_BLIT_A2) {
        if (r->pa) t14_mix_quads(B04_BLIT_A2,dst,r->sbase,r->F,1u);
        else t14_mix_quads(B04_BLIT_A2,dst,r->sbase,r->F,0u);
    } else if (k==B04_BLIT_C2) t14_mix_quads(B04_BLIT_C2,dst,r->sbase,r->F,r->pa);
    else if (k==B04_BLIT_F) t14_mix_quads(B04_BLIT_F,dst,r->sbase,r->F,r->pa);
    else t14_mix_quads(4u,dst,bands->b52[y].sbase,bands->b52[y].F,1u);
}
static void t14_shuffle_report(void)
{
    const T14Shuffle *m=&t14_shuffle;
    char line[288];
    snprintf(line,sizeof(line),"T14_SHUFFLE hits=%u c2_px=%llu a2_px=%llu f_px=%llu d2_px=%llu "
            "skip=kind:%u,step:%u,span:%u,width:%u,phase:%u",m->skip[0],
            (unsigned long long)m->pixels[0],(unsigned long long)m->pixels[1],
            (unsigned long long)m->pixels[2],(unsigned long long)m->pixels[4],
            m->skip[1],m->skip[2],m->skip[3],m->skip[4],m->skip[5]);
    b04_sw_evidence(line);
}
