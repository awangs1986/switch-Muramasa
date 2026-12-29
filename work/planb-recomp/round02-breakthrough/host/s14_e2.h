#pragma once
#include <stdint.h>
#include <string.h>

/* E2/428057 only. The caller checks both independent spans before entry
 * and keeps the original residual MMX operation (including its registers).
 * The lane difference is [-255,255], so PSUBSW can never saturate. PMULLW
 * retains the low word irrespective of signedness. After PSRLW 8 the
 * quotient fits in a byte, and PADDB is modular, without saturation. */
static inline uint8_t s14_byte(uint8_t d,uint8_t s,uint16_t a)
{
    uint16_t delta=(uint16_t)((int)s-(int)d);
    uint16_t product=(uint16_t)((uint32_t)delta*(uint32_t)a);
    return (uint8_t)(d+(product>>8));
}

#if defined(B04_BLIT_NEON)
static inline uint8x16_t s14_mix16(uint8x16_t d,uint8x16_t s,uint16_t a)
{
    uint16x8_t lo=vmulq_n_u16(vsubl_u8(vget_low_u8(s),vget_low_u8(d)),a);
    uint16x8_t hi=vmulq_n_u16(vsubl_u8(vget_high_u8(s),vget_high_u8(d)),a);
    return vaddq_u8(d,vcombine_u8(vshrn_n_u16(lo,8),vshrn_n_u16(hi,8)));
}
#endif

/* Actual spans are multiples of eight, with no alignment guarantee. Read
 * exactly the requested bytes even for a span ending on a page boundary. */
static inline void s14_blend(uint8_t *d,const uint8_t *s,uint32_t n,uint16_t a)
{
#if defined(B04_BLIT_NEON)
    while(n>=32u){
        uint8x16_t d0=vld1q_u8(d),d1=vld1q_u8(d+16);
        uint8x16_t s0=vld1q_u8(s),s1=vld1q_u8(s+16);
        vst1q_u8(d,s14_mix16(d0,s0,a));
        vst1q_u8(d+16,s14_mix16(d1,s1,a));
        d+=32;s+=32;n-=32;
    }
    if(n>=16u){
        vst1q_u8(d,s14_mix16(vld1q_u8(d),vld1q_u8(s),a));
        d+=16;s+=16;n-=16;
    }
    if(n>=8u){
        uint8x8_t dst=vld1_u8(d);
        uint16x8_t word=vmulq_n_u16(vsubl_u8(vld1_u8(s),dst),a);
        vst1_u8(d,vadd_u8(dst,vshrn_n_u16(word,8)));
        d+=8;s+=8;n-=8;
    }
#endif
    for(uint32_t i=0;i<n;i++)d[i]=s14_byte(d[i],s[i],a);
}

static inline uint8_t s14_ref(uint8_t d,uint8_t s,uint16_t a)
{
    int diff=(int)s-(int)d;
    int factor=a<32768u?(int)a:(int)a-65536;
    unsigned high=(uint16_t)(diff*factor)>>8;
    return (uint8_t)(d+high);
}

/* Exhaust all source/destination pairs at the arithmetic boundaries and
 * exercise every low-word factor with mixed inputs. Guard both ends, vary
 * source and destination alignment, check the tail separately. */
static int s14_selftest(void)
{
    static const uint16_t alphas[]={0,1,2,63,127,128,129,254,255,256,257,0x7fff,0x8000,0xff00,0xffff};
    uint8_t src[288],dst[288],ref[288];
    for(unsigned i=0;i<sizeof src;i++)src[i]=(uint8_t)i;
    for(unsigned k=0;k<sizeof alphas/sizeof alphas[0];k++){
        for(unsigned d=0;d<256u;d++){
            unsigned o=1u+(d&15u);
            memset(dst,0x8c,sizeof dst);
            memset(dst+o,d,256);
            memcpy(ref,dst,sizeof dst);
            for(unsigned j=0;j<256u;j++)ref[o+j]=s14_ref((uint8_t)d,src[j],alphas[k]);
            s14_blend(dst+o,src,256,alphas[k]);
            if(memcmp(ref,dst,sizeof ref))return 0;
        }
    }
    for(unsigned a=0;a<65536u;a++){
        unsigned off=1u+(a&15u),so=(a>>4)&15u,n=1u+((a>>8)&127u);
        memset(dst,0xcd,sizeof dst);
        memcpy(ref,dst,sizeof dst);
        for(unsigned j=0;j<n;j++){
            dst[off+j]=(uint8_t)(a+239u*j);
            ref[off+j]=s14_ref(dst[off+j],src[so+j],(uint16_t)a);
        }
        s14_blend(dst+off,src+so,n,(uint16_t)a);
        if(memcmp(ref,dst,sizeof ref))return 0;
    }
    return 1;
}
