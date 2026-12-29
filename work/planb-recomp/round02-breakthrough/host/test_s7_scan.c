/* Build with cl /O2 /W4 /WX /std:c11 test_s7_scan.c on Windows.
 * Standalone byte boundary checks. No guest process or assets required. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../b04_horizontal.c"
static uint8_t heap[65536];
static int b04_native_leaves_enabled=1,b04_mem_bookkeeping,g_pc,b04_pc_diag_active;
static int watch_active,startupinfo_watch_active,obj_watch_on,b04_slot_on,b04_t29_trace_active;
static uint32_t tls_mbc_ptd=128;
static uint32_t b04_read32(uint32_t p) {
    if (p==0x00533518u || p==128+0x68) return 256;
    if (p==0x005336f8u || p==128+0x6c) return 1;
    return 0;
}
static uint32_t b04_blit_avail(uint32_t p) {return p<sizeof heap?(uint32_t)sizeof heap-p:0;}
static const uint8_t *t14_heap_known(uint32_t p,uint32_t n){return b04_blit_avail(p)>=n?heap+p:NULL;}
static const uint8_t *b04_mem8_ptr(uint32_t p){assert(p<sizeof heap);return heap+p;}
static void t28_cfg_add64(volatile uint64_t *v, uint64_t inc){*v+=inc;}
static uint64_t t28_cfg_ld64(const volatile uint64_t *v){return *v;}
void b04_sw_evidence(const char *s){(void)s;}
#include "s7_scan.inc"
static void set32(uint32_t p,uint32_t x){memcpy(heap+p,&x,4);}
static uint32_t seed=31;
static uint32_t rnd(void){seed=seed*1664525u+1013904223u;return seed>>8;}
static void exercise(uint32_t n,int inner) {
    const uint32_t start=65536u-n, ctx=2048, sp=20000;
    uint8_t *src=heap+start;
    uint32_t a=0,stop=n;
    memset(heap+ctx,0,0x1e8c);
    for(uint32_t i=0;i<n;++i)src[i]=(uint8_t)rnd();
    if(!inner){
        stop=rnd()%(n+1);
        set32(ctx+0xdf8,start+stop+4);
        for(uint32_t j=0;j<3;++j)set32(ctx+0xe8c+j*4,start+rnd()%n);
    }
    uint32_t p=b04_s7_last_plain(start,ctx,sp,inner);
    assert(p>=start && p<start+n);
    while(start+a<p){
        assert(a<stop && src[a]!=0);
        if(inner){
            assert(src[a]!='[' && src[a]!='<' && src[a]!='{' && src[a]!='/');
            a+= (src[a]>=0x81 && src[a]<=0xfe && a+1<n && src[a+1]) ? 2u:1u;
        }else{
            assert(src[a]!='"' && src[a]!='<' && src[a]!='/' && src[a]!=13 && src[a]!=10);
            for(uint32_t j=0;j<3;++j){uint32_t key;memcpy(&key,heap+ctx+0xe8c+4*j,4);assert(key!=start+a);}
            ++a;
        }
    }
    assert(a+start==p);
}
static void rewrite(const uint8_t *src,uint32_t size){
    uint8_t *x=malloc(size+1),*y=malloc(size+1); assert(x&&y);
    memcpy(x,src,size); memcpy(y,src,size);
    x[size]=y[size]=0;
    unsigned ca=0,cb=0;
    uint32_t na=size,nb=size;
    b04_horizontal_prefix_filter(0);
    x=b04_horizontal_rewrite_script_ref("ma00_test.nss",x,&na,&ca);
    b04_horizontal_prefix_filter(1);
    y=b04_horizontal_rewrite_script_ref("ma00_test.nss",y,&nb,&cb);
    assert(na==nb && ca==cb && memcmp(x,y,na)==0);
    free(x);free(y);
}
int main(int argc,char **argv){
    b04_s7_init();
    for(unsigned i=0x81;i<=0xfe;i++)heap[256+0x1d+i]=4;
    for(unsigned i=0;i<100000;i++)exercise(1+rnd()%1024,(int)(i&1));
    assert(s7_outer>0 && s7_inner>0);
    assert(b04_s7_last_plain(65530,2048,65531,1)==65530);
    for(size_t j=0;j<B04_T27_HMAP_N;j++){
        char s[256];
        int len=snprintf(s,sizeof s,"\x81T %s(0) _%s(0) %s",b04_h_map[j].from,b04_h_map[j].from,b04_h_map[j].from);
        rewrite((const uint8_t*)s,(uint32_t)len);
    }
    if(argc==2) {
        FILE *f=fopen(argv[1],"rb");assert(f);fseek(f,0,SEEK_END);
        long n=ftell(f);assert(n>0 && n<2000000); rewind(f);
        uint8_t *p=malloc((size_t)n);assert(p && fread(p,1,(size_t)n,f)==(size_t)n);fclose(f);
        rewrite(p,(uint32_t)n);free(p);
    }
    printf("S7 PASS cases=100000 map=%u real=%d outer=%llu inner=%llu\n",
        (unsigned)B04_T27_HMAP_N,argc==2,(unsigned long long)s7_outer,(unsigned long long)s7_inner);
    return 0;
}
