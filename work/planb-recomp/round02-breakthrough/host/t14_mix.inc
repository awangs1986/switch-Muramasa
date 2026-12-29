/* Alternative CPU-band kernels, deliberately independent of the T07
 * diagnostic routes. The full plan supplied the entire source range and
 * proved non-overlap. Keep the original walker for tails and dynamic rows.
 *
 * A2 min(255, d + x) = min(d, 255 - x) + x, without setting FPSR.QC.
 * For C2 the two masks complement BOTH inputs before the multiply. An
 * upper-branch output byte is complemented once more, including the alpha
 * lane whose threshold is zero. The narrowing shift discards the ninth
 * bit, exactly as in the original (255 - product) & 255. */
static atomic_uint_fast64_t t14_mix_pixels[2];

static B04_ALWAYS_INLINE uint8x16_t t14_sat8(uint8x16_t d,uint8x16_t x)
{
    return vaddq_u8(vminq_u8(d,vmvnq_u8(x)),x);
}
static B04_ALWAYS_INLINE uint8x16_t t14_curve8(uint8x16_t d,uint8x16_t s)
{
    const uint8x16_t cut=vreinterpretq_u8_u32(vdupq_n_u32(0x007f7f7fu));
    uint8x16_t flip=vcgtq_u8(d,cut);
    uint8x16_t x=veorq_u8(d,flip),y=veorq_u8(s,flip);
    uint16x8_t lo=vmull_u8(vget_low_u8(x),vget_low_u8(y));
    uint16x8_t hi=vmull_u8(vget_high_u8(x),vget_high_u8(y));
    return veorq_u8(flip,vcombine_u8(vshrn_n_u16(lo,7),vshrn_n_u16(hi,7)));
}
static B04_ALWAYS_INLINE uint8x16_t t14_mix4(unsigned k,uint8x16_t d,uint8x16_t s,
                                            unsigned factor,unsigned alpha)
{
    uint16x8_t wl=vdupq_n_u16(factor),wh=wl;
    if (alpha) b04_blit_neon_walpha(&wl,&wh,s,factor);
    if (k==B04_BLIT_A2) {
        uint8x16_t inc;
        if (!alpha) inc=t07_scale(s,vdup_n_u8((uint8_t)factor));
        else {
            uint8x16_t w=vcombine_u8(vmovn_u16(wl),vmovn_u16(wh));
            inc=t14_product(w,s);
        }
        return t14_sat8(d,inc);
    }
    return b04_blit_neon_blend(d,t14_curve8(d,s),wl,wh);
}
static B04_ALWAYS_INLINE uint8x16_t t14_read4(const uint8_t *page,uint32_t p,uint32_t step)
{
    uint32_t q[4];
    for (unsigned v=0;v<4u;++v,p+=step) memcpy(&q[v],page+(p>>16)*4u,4u);
    return vreinterpretq_u8_u32(vld1q_u32(q));
}
static B04_ALWAYS_INLINE void t14_mix_body(unsigned k,const B04BlitRow *r,unsigned n,
                                           unsigned linear,unsigned alpha)
{
    uint32_t p=r->P,step=r->R,f=r->F;
    uint8_t *dst=r->dst;
    const uint8_t *page=linear?r->src:r->sbase;
    for (unsigned x=0;x<n;x+=8u,dst+=32u,p+=8u*step) {
        uint8x16_t d0=vld1q_u8(dst),d1=vld1q_u8(dst+16u);
        uint8x16_t s0=linear?vld1q_u8(page+4u*x):t14_read4(page,p,step);
        uint8x16_t s1=linear?vld1q_u8(page+4u*x+16u):t14_read4(page,p+4u*step,step);
        vst1q_u8(dst,t14_mix4(k,d0,s0,f,alpha));
        vst1q_u8(dst+16u,t14_mix4(k,d1,s1,f,alpha));
    }
}
static bool t14_mix_row(unsigned k,const B04BlitRow *r,unsigned n)
{
    if (r->F>255u || n<8u || (n&7u) || r->S || k>B04_BLIT_A2 ||
        r->n!=(k==B04_BLIT_C2?n:n*4u)) return false;
    unsigned linear=r->variant==B04_BV_LINEAR;
    if (linear?!r->src:r->variant!=B04_BV_PAGE || !r->sbase) return false;
    if (k==B04_BLIT_A2 && !r->pa) {
        if (linear) t14_mix_body(B04_BLIT_A2,r,n,1,0);
        else t14_mix_body(B04_BLIT_A2,r,n,0,0);
    } else if (k==B04_BLIT_C2 && !r->pa) {
        if (linear) t14_mix_body(B04_BLIT_C2,r,n,1,0);
        else t14_mix_body(B04_BLIT_C2,r,n,0,0);
    } else {
        if (k==B04_BLIT_C2) t14_mix_body(B04_BLIT_C2,r,n,linear,1);
        else t14_mix_body(B04_BLIT_A2,r,n,linear,1);
    }
    return true;
}

static bool t14_mix_vectors(void)
{
    /* Exhaust byte pairs in each color and alpha lane. Compare both the
     * saturated result and representative constant/alpha weights. */
    const uint8_t factors[]={0,1,3,64,127,128,254,255};
    uint32_t n=0,bad=0;
    for (unsigned i=0;i<256u;++i) for (unsigned j=0;j<256u;j+=4u) {
        uint32_t values[4];
        for (unsigned v=0;v<4u;++v) values[v]=(j+v)*0x01010101u;
        uint8x16_t d=vdupq_n_u8((uint8_t)i);
        uint8x16_t s=vreinterpretq_u8_u32(vld1q_u32(values));
        uint8x16_t got=t14_sat8(d,s),expected=vqaddq_u8(d,s);
        bad+=!!vmaxvq_u8(veorq_u8(got,expected));
        ++n;
        for (unsigned pa=0;pa<2;++pa) for (unsigned fi=0;fi<sizeof(factors);++fi) {
            uint32_t f=factors[fi];
            uint16x8_t wl=vdupq_n_u16(f),wh=wl;
            if (pa) b04_blit_neon_walpha(&wl,&wh,s,f);
            got=t14_mix4(B04_BLIT_A2,d,s,f,pa);
            expected=b04_blit_neon_add(d,s,wl,wh);
            bad+=!!vmaxvq_u8(veorq_u8(got,expected));
            got=t14_mix4(B04_BLIT_C2,d,s,f,pa);
            expected=b04_blit_neon_c2(d,s,wl,wh);
            bad+=!!vmaxvq_u8(veorq_u8(got,expected));
            n+=2u;
        }
    }
    char line[104];
    snprintf(line,sizeof(line),"T14_VECTOR mixes=%u bad=%u",n,bad);
    b04_sw_evidence(line);
    return !bad;
}
