static void t14_add_span(uint8_t *dst,const uint8_t *src,uint32_t bytes,
                         uint32_t kind,uint32_t phase,uint32_t step,uint64_t fixed)
{
#ifdef B04_BLIT_NEON
    const uint8x16_t fill=vreinterpretq_u8_u64(vdupq_n_u64(fixed));
    for (uint32_t i=0;i<bytes;i+=16u) {
        uint8x16_t source;
        if (kind==T14_SOLID) source=fill;
        else if (kind==T14_LINEAR) source=vld1q_u8(src+i);
        else {
            uint32_t q[4];
            for (unsigned k=0;k<4u;k++) {
                memcpy(&q[k],src+(phase>>16)*4u,4u);
                phase+=step;
            }
            source=vreinterpretq_u8_u32(vld1q_u32(q));
        }
        vst1q_u8(dst+i,vqaddq_u8(vld1q_u8(dst+i),source));
    }
#else
    uint8_t pair[8];
    memcpy(pair,&fixed,sizeof(pair));
    for (uint32_t i=0;i<bytes;i+=4u) {
        const uint8_t *source = kind==T14_SOLID ? pair+(i&4u) :
                                kind==T14_LINEAR ? src+i : src+(phase>>16)*4u;
        for (unsigned j=0;j<4u;++j) {
            unsigned sum=dst[i+j]+source[j];
            dst[i+j]=(uint8_t)(sum>255u ? 255u : sum);
        }
        phase+=step;
    }
#endif
}

/* Reconstruct the *last* iteration after a validated full span. The
 * linear loop leaves even registers holding source quadwords and odd
 * registers holding output quadwords. The solid loop overwrites MM0
 * a second time. PAGE has different live ESI/EDI and packed MM4..7.
 * All three continuations compare EDX immediately, overwriting the
 * lifted flags. Leave odd tails and all masked operations untouched. */
static uint64_t t14_add_qword(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v,p,sizeof(v));
    return v;
}
static void t14_add_ends(uint64_t regs[8],const uint8_t *dst,const uint8_t *src,
                         uint32_t bytes,unsigned kind,uint32_t phase,
                         uint32_t step,uint64_t solid)
{
    const uint8_t *end=dst+bytes;
    if (kind==T14_SOLID) {
        regs[0]=t14_add_qword(end-8);
        for (unsigned k=1;k<7;++k) regs[k]=t14_add_qword(end-64+8u*k);
        regs[7]=solid;
    } else if (kind==T14_LINEAR) {
        for (unsigned k=0;k<4;++k) {
            regs[k*2u]=t14_add_qword(src+bytes-32+8u*k);
            regs[k*2u+1u]=t14_add_qword(end-32+8u*k);
        }
    } else {
        uint32_t samples[4];
        uint32_t p=phase+step*(bytes/4u-4u);
        for (unsigned k=0;k<4;++k,p+=step) {
            regs[k]=t14_add_qword(end-32+8u*k);
            memcpy(samples+k,src+4u*(p>>16),4u);
        }
        regs[4]=samples[0]|((uint64_t)samples[1]<<32);
        regs[5]=samples[1];
        regs[6]=samples[2]|((uint64_t)samples[3]<<32);
        regs[7]=samples[3];
    }
}
