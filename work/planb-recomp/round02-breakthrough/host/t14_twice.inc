/* Two consecutive destination rows can use identical transformed source
 * data at non-1:1 scales. Compare the live, already validated row views.
 * Even if the source repeats, each destination has its own base and
 * blend. A call or scheduler range boundary ends the reuse. */
static atomic_uint_fast64_t t14_paired[5],t14_solid_pixels;
static B04_ALWAYS_INLINE uint8x16_t t14_product(uint8x16_t d,uint8x16_t s)
{
    return vcombine_u8(vshrn_n_u16(vmull_u8(vget_low_u8(d),vget_low_u8(s)),8),
                       vshrn_n_u16(vmull_u8(vget_high_u8(d),vget_high_u8(s)),8));
}
static B04_ALWAYS_INLINE void t14_apply_twice(unsigned k,const uint8_t *page,
        uint8_t *a,uint8_t *b,unsigned width,uint32_t p,uint32_t step,
        uint32_t weight,unsigned alpha)
{
    uint16x8_t wl=vdupq_n_u16(weight),wh=wl;
    for (unsigned x=0;x<width;x+=4u) {
        uint32_t q[4];
        for (unsigned i=0;i<4u;++i) {
            memcpy(&q[i],page+4u*(p>>16),4u);
            p+=step;
        }
        uint8x16_t s=vreinterpretq_u8_u32(vld1q_u32(q));
        uint8x16_t d=vld1q_u8(a),e=vld1q_u8(b);
        if (alpha) b04_blit_neon_walpha(&wl,&wh,s,weight);
        if (k==B04_BLIT_A2) {
            uint8x16_t inc=b04_blit_neon_add(vdupq_n_u8(0),s,wl,wh);
            d=vqaddq_u8(d,inc);
            e=vqaddq_u8(e,inc);
        } else if (k==B04_BLIT_C2) {
            d=b04_blit_neon_c2(d,s,wl,wh);
            e=b04_blit_neon_c2(e,s,wl,wh);
        } else if (k==B04_BLIT_F) {
            d=b04_blit_neon_blend(d,s,wl,wh);
            e=b04_blit_neon_blend(e,s,wl,wh);
        } else {
            d=b04_blit_neon_blend(d,t14_product(d,s),wl,wh);
            e=b04_blit_neon_blend(e,t14_product(e,s),wl,wh);
        }
        vst1q_u8(a,d); vst1q_u8(b,e);
        a+=16u; b+=16u;
    }
}

static bool t14_pair_rows(unsigned k,unsigned y,uint8_t *dst)
{
    const T11Draw *d=&t11.draw;
    const GpuRow *next=&d->rows[y+1u].cmd;
    unsigned n=d->rows[y].cmd.count;
    if (!next->mode || next->count!=n || (n&3u) || n<64u) return false;
    uint8_t *other=bands->out+((y+1u)*GW+next->x)*4u;
    if (k==4u) {
        const B04B52Row *a=&bands->b52[y],*b=a+1;
        if (a->variant!=B04_B52_V_PAGE_A || b->variant!=a->variant ||
            !a->sbase || a->sbase!=b->sbase || a->P!=b->P || a->R!=b->R ||
            a->S || b->S || a->F!=b->F || a->tail || b->tail ||
            a->groups!=n/2u || b->groups!=a->groups) return false;
        t14_apply_twice(4u,a->sbase,dst,other,n,a->P,a->R,a->F,1u);
        return true;
    }
    if (k>=3u) return false;
    const B04BlitRow *a=&bands->cf[y],*b=a+1;
    if (a->variant!=B04_BV_PAGE || b->variant!=a->variant ||
        !a->sbase || a->sbase!=b->sbase || a->P!=b->P || a->R!=b->R ||
        a->S || b->S || a->F!=b->F || a->pa!=b->pa || a->n!=b->n ||
        a->n!=(k==B04_BLIT_C2?n:n*4u)) return false;
    if (k==B04_BLIT_A2) t14_apply_twice(B04_BLIT_A2,a->sbase,dst,other,n,a->P,a->R,a->F,a->pa);
    else if (k==B04_BLIT_C2) t14_apply_twice(B04_BLIT_C2,a->sbase,dst,other,n,a->P,a->R,a->F,a->pa);
    else t14_apply_twice(B04_BLIT_F,a->sbase,dst,other,n,a->P,a->R,a->F,a->pa);
    return true;
}

static void t14_solid_row(const B04BlitRow *r,uint8_t *dst)
{
    uint32_t quad[4]={r->color,r->color2,r->color,r->color2};
    uint8x16_t fill=t07_scale(vreinterpretq_u8_u32(vld1q_u32(quad)),vdup_n_u8((uint8_t)r->F));
    for (unsigned x=0;x<r->n;x+=64u) {
        uint8x16_t a=vld1q_u8(dst+x), b=vld1q_u8(dst+x+16u);
        uint8x16_t c=vld1q_u8(dst+x+32u),e=vld1q_u8(dst+x+48u);
        vst1q_u8(dst+x,vqaddq_u8(a,fill)); vst1q_u8(dst+x+16u,vqaddq_u8(b,fill));
        vst1q_u8(dst+x+32u,vqaddq_u8(c,fill)); vst1q_u8(dst+x+48u,vqaddq_u8(e,fill));
    }
}
static void t14_pair_report(void)
{
    char line[212];
    snprintf(line,sizeof(line),"T14_TWICE c2_px=%llu a2_px=%llu f_px=%llu d2_px=%llu solid_px=%llu",
             (unsigned long long)atomic_load(&t14_paired[0]),
             (unsigned long long)atomic_load(&t14_paired[1]),
             (unsigned long long)atomic_load(&t14_paired[2]),
             (unsigned long long)atomic_load(&t14_paired[4]),
             (unsigned long long)atomic_load(&t14_solid_pixels));
    b04_sw_evidence(line);
}
