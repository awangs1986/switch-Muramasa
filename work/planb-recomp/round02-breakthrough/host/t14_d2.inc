/* Four-pixel D2 kernel for prevalidated, disjoint horizontal spans.
 * The original two-pixel zero-alpha skip is exactly the identity for
 * this multiply mode. No opaque shortcut, no 255/256 substitution.
 * Both the product and the alpha weight are truncated before lerp.
 * The original pair and one-pixel tail remain the fallback. */
static bool t14_d2_quad_ok(const B04B52Row *r, unsigned width)
{
    return (b04_t14_options&8u) && r->kind==B04_B52_D2 && r->F<=255u &&
           width>=4u && !(width&3u) && !r->tail && r->groups==width/2u &&
           ((r->variant==B04_B52_V_LIN_A && r->src) ||
            (r->variant==B04_B52_V_PAGE_A && r->sbase));
}

static B04_ALWAYS_INLINE void t14_d2_quad(uint8_t *dst, uint8x16_t s, uint32_t f)
{
    uint8x16_t d=vld1q_u8(dst);
    uint16x8_t wl,wh;
    b04_blit_neon_walpha(&wl,&wh,s,f);
    uint16x8_t lo=vmull_u8(vget_low_u8(d),vget_low_u8(s));
    uint16x8_t hi=vmull_u8(vget_high_u8(d),vget_high_u8(s));
    uint8x16_t product=vcombine_u8(vshrn_n_u16(lo,8),vshrn_n_u16(hi,8));
    vst1q_u8(dst,b04_blit_neon_blend(d,product,wl,wh));
}

static void t14_d2_row(const B04B52Row *r)
{
    uint8_t *dst=r->dst;
    const uint32_t f=r->F, step=r->R, width=r->groups*2u;
    if (r->variant==B04_B52_V_LIN_A) {
        const uint8_t *src=r->src;
        for (unsigned x=0;x<width;x+=4u)
            t14_d2_quad(dst+x*4u,vld1q_u8(src+x*4u),f);
    } else {
        uint32_t p=r->P;
        for (unsigned x=0;x<width;x+=4u) {
            uint32_t q[4];
            for (unsigned v=0;v<4u;++v) {
                memcpy(&q[v],r->sbase+(p>>16)*4u,4u);
                p+=step;
            }
            t14_d2_quad(dst+x*4u,vreinterpretq_u8_u32(vld1q_u32(q)),f);
        }
    }
}

/* Deterministic device vectors exercise LIN_A even on routes where the
 * content only uses PAGE_A. Compare all channels and the guard words
 * against the original pair path before admitting any checked call. */
static bool t14_d2_vectors(void)
{
    uint32_t src[48],expected[32],actual[32];
    const uint8_t factors[]={0,1,64,127,128,253,254,255};
    const uint8_t alpha[]={0,0,255,255,0,255,1,254,127,128,13,0};
    unsigned n=0,bad=0,skip=0;
    for (unsigned x=0;x<48u;++x)
        src[x]=(((uint32_t)alpha[x%12u])<<24)|((x*0x125af37u+0x3456deu)&0xffffffu);
    for (unsigned mode=0;mode<4u;++mode)
        for (unsigned w=4;w<=24;w+=4u)
            for (unsigned i=0;i<sizeof(factors);++i) {
                B04B52Row r={0};
                r.kind=B04_B52_D2;
                r.variant=mode?B04_B52_V_PAGE_A:B04_B52_V_LIN_A;
                r.P=mode==2u?0x2dffffu:0x0107ffu;
                r.R=mode==1u?0x97feu:mode==2u?(uint32_t)-0x168acu:mode==3u?0u:65536u;
                r.src=(const uint8_t*)(src+1);
                r.sbase=(const uint8_t*)src;
                r.F=factors[i]; r.groups=w/2u;
                for (unsigned x=0;x<32u;++x) actual[x]=expected[x]=x*0x7514b003u+i*744311u;
                r.dst=(uint8_t*)(expected+1);
                if (mode) b04_b52_pair_d2a_samp(&r,0);
                else b04_b52_lin_a_d2(&r);
                r.dst=(uint8_t*)(actual+1);
                if (!t14_d2_quad_ok(&r,w)) ++skip;
                else t14_d2_row(&r);
                ++n;
                if (memcmp(actual,expected,sizeof(expected))) ++bad;
                r.tail=1;
                if (t14_d2_quad_ok(&r,w)) ++bad;
                r.tail=0;
                if (t14_d2_quad_ok(&r,w-1u) || t14_d2_quad_ok(&r,w+4u)) ++bad;
            }
    char line[144];
    snprintf(line,sizeof(line),"T14_QUAD_TEST n=%u linear=%u page=%u bad=%u skipped=%u",n,n/4u,n*3u/4u,bad,skip);
    b04_sw_evidence(line);
    return !bad && !skip;
}
