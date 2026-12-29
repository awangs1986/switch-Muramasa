/* Standalone Windows test, no game assets. Compare the complete output
 * and terminal MMX values with the original groups in 419813/419A5E/
 * 419BA2, using the same little-endian MOVQ / MOVD lane order. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "t14_add.h"
#include "t14_add_native.inc"

static uint32_t noise=0x13579bdfu;
static uint32_t next_word(void)
{
    noise^=noise<<13;
    noise^=noise>>17;
    noise^=noise<<5;
    return noise;
}
static uint64_t load_q(const uint8_t *p)
{
    uint64_t n=0;
    for (unsigned i=0;i<8;++i) n|=(uint64_t)p[i]<<(8*i);
    return n;
}
static uint64_t sat_store(uint8_t *p,uint64_t arg)
{
    for (unsigned i=0;i<8;++i) {
        unsigned v=p[i]+(uint8_t)(arg>>(8*i));
        p[i]=(uint8_t)(v<255u?v:255u);
    }
    return load_q(p);
}
static uint32_t read_d(const uint8_t *src,uint32_t *p,uint32_t step)
{
    const uint8_t *q=src+(*p>>16)*4u;
    *p+=step;
    return q[0]+((uint32_t)q[1]<<8)+((uint32_t)q[2]<<16)+((uint32_t)q[3]<<24);
}
static void literal(unsigned kind,uint8_t *p,const uint8_t *src,unsigned n,
                    uint32_t phase,uint32_t step,uint64_t fixed,uint64_t r[8])
{
    if (kind==T14_LINEAR) {
        for (unsigned i=0;i<n;i+=32u)
            for (unsigned j=0;j<4u;++j) {
                r[j*2u]=load_q(src+i+8u*j);
                r[j*2u+1u]=sat_store(p+i+8u*j,r[j*2u]);
            }
    } else if (kind==T14_SOLID) {
        r[7]=fixed;
        for (unsigned i=0;i<n;i+=64u) {
            for (unsigned j=0;j<7u;++j) r[j]=sat_store(p+i+8u*j,r[7]);
            r[0]=sat_store(p+i+56u,r[7]);
        }
    } else {
        for (unsigned i=0;i<n;i+=32u) {
            for (unsigned j=0;j<4u;++j) {
                unsigned a=(j==0)?1u:2u*j;
                r[a]=read_d(src,&phase,step);
                r[a+1u]=read_d(src,&phase,step);
                r[a]|=r[a+1u]<<32;
                r[j]=sat_store(p+i+8u*j,r[a]);
            }
        }
    }
}
int main(void)
{
    uint8_t src[8192+32],expected[4096+32],actual[4096+32];
    const int32_t steps[]={0,1,0x8000,0xffff,0x10000,0x14567,-1,-0x78ab,-0x10000,-0x15432};
    unsigned total=0;
    for (unsigned op=0;op<3u;++op) for (unsigned k=0;k<512u;++k) {
        unsigned group=op==T14_PAGE?32u:64u;
        unsigned n=(2u+k%(4096u/group-1u))*group;
        uint32_t step=(uint32_t)steps[k%10u];
        uint32_t phase=(next_word()&0xffffu)+((int32_t)step<0?(1600u<<16):0u);
        uint64_t solid=((uint64_t)next_word()<<32)|next_word();
        unsigned a=k%13u,b=(k*7u)%11u;
        for (unsigned i=0;i<sizeof(src);++i) src[i]=(uint8_t)next_word();
        for (unsigned i=0;i<sizeof(actual);++i) actual[i]=expected[i]=(uint8_t)next_word();
        uint64_t regs[8]={0},ref[8]={0};
        literal(op,expected+a,src+b,n,phase,step,solid,ref);
        t14_add_span(actual+a,src+b,n,op,phase,step,solid);
        t14_add_ends(regs,actual+a,src+b,n,op,phase,step,solid);
        if (memcmp(expected,actual,sizeof(actual)) || memcmp(regs,ref,sizeof(ref))) {
            printf("T14_ADD_TEST fail=1 kind=%u case=%u\n",op,k);
            return 1;
        }
        ++total;
    }
    printf("T14_ADD_TEST cases=%u mmx=%u bad=0\n",total,total*8u);
    return 0;
}
