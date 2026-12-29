/* Standalone MSVC differential test. Does not require game data. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define B04_S8_COLS 128u
typedef struct {
    uint32_t width, word, extra;
    uint8_t *gray, *pixel;
    uint8_t g[B04_S8_COLS], p[4*B04_S8_COLS];
} B04S8Trial;
static unsigned char heap[1024];
static int b04_native_leaves_enabled=1,b04_mem_bookkeeping,b04_pc_diag_active;
static int watch_active,startupinfo_watch_active,obj_watch_on,b04_slot_on;
static uint8_t *t14_heap_known(uint32_t p,uint32_t n){
    return p<sizeof(heap) && n<=sizeof(heap)-p ? heap+p:NULL;
}
static void t27_npa_add64(volatile uint64_t *v,uint64_t n){ *v+=n; }
static uint64_t t27_npa_ld64(volatile uint64_t *v){return *v;}
static void b04_sw_evidence(const char *s){puts(s);}
#include "s8_glyph.inc"

static uint32_t rng=1024;
static uint32_t next32(void){rng=rng*1664525u+1013904223u;return rng;}
/* Reference one lifted iteration including the AL write on transparent pixels. */
static void one(unsigned kind,uint32_t x,uint8_t *mem,uint32_t *a,uint32_t *q)
{
    uint32_t color;
    memcpy(&color,mem+24,4);
    uint8_t sample=mem[64+x];
    *a=(*a&0xffffff00u)|sample;
    if(sample){
        sample=(uint8_t)(sample+sample);
        sample=(uint8_t)(sample+sample);
        --sample;
        mem[64+x]=sample;
        *a=color|((uint32_t)sample<<24);
        uint32_t at=(kind>=2)?*q:257u+4u*x;
        memcpy(mem+at,a,4);
        if(kind==1){
            if(*q==2){memcpy(mem+at-4,a,4);memcpy(mem+at-8,a,4);}
            *q+=1;
        }
    }
    if(kind>=2)*q+=4;
}
int main(void)
{
    s8_glyph_init();
    B04S8Trial trial;
    uint8_t saved[1024],ref[1024];
    for(unsigned i=0;i<24000;++i){
        unsigned kind=i%4, n=2u+next32()%127u;
        uint32_t a=next32(), q=kind>=2?257u:0u;
        for(unsigned k=0;k<sizeof heap;++k)heap[k]=(uint8_t)(next32()>>24);
        for(unsigned k=0;k<n;++k)if(i%5u==0u || (next32()&3u)==0u)heap[64+k]=0;
        memcpy(saved,heap,sizeof heap);memcpy(ref,heap,sizeof heap);
        uint32_t ra=a,rq=q,va=a,vq=q;
        for(unsigned x=0;x<n;x++)one(kind,x,ref,&ra,&rq);
        b04_s8_glyph_mode=2;
        assert(b04_s8_glyph_prefix(&trial,kind,n,64,257,16,&va,kind?&vq:NULL)==0);
        assert(!memcmp(saved,heap,sizeof heap) && va==a && vq==q);
        memcpy(heap,ref,sizeof heap);
        b04_s8_glyph_check(&trial,n,ra,rq);
        assert(!s8_gbad);
        b04_s8_glyph_mode=1;
        memcpy(heap,saved,sizeof heap);
        uint32_t last=b04_s8_glyph_prefix(&trial,kind,n,64,257,16,&a,kind?&q:NULL);
        assert(last==n-1);
        one(kind,last,heap,&a,&q);
        assert(!memcmp(ref,heap,sizeof heap) && a==ra && q==rq);
    }
    uint32_t a=7;
    memcpy(saved,heap,sizeof heap);
    assert(!b04_s8_glyph_prefix(&trial,0,8,64,65,16,&a,NULL));
    assert(!b04_s8_glyph_prefix(&trial,0,8,64,24,16,&a,NULL));
    assert(!b04_s8_glyph_prefix(&trial,0,8,64,1000,16,&a,NULL));
    assert(!b04_s8_glyph_prefix(&trial,0,129,64,257,16,&a,NULL));
    assert(!b04_s8_glyph_prefix(&trial,0,1,64,257,16,&a,NULL));
    assert(!b04_s8_glyph_prefix(&trial,0,8,64,UINT32_MAX-16,16,&a,NULL));
    assert(!memcmp(saved,heap,sizeof heap) && a==7);
    s8_glyph_end();
    puts("S8_GLYPH PASS: 24000 pairs and six guarded fallbacks");
    return 0;
}
