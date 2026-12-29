/* Win64 isolated scratch directory, no game data needed. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define T27_NPA_PATH_MAX 240
#define NPA_HEADER_BYTES 41u
#define NPA_DIR_LIMIT (4u*1024u*1024u)
typedef struct {uint32_t name_off,name_size,dir_index;} B04NpaEntryIndex;
typedef struct {
    uint8_t compressed, encrypted, *dir;
    uint32_t key,count,dir_size,slot_mask;
    FILE *f;
    B04NpaEntryIndex *entries;
    uint32_t *slots;
} B04NpaArchive;
static int oom;
static uint64_t b04_p2_now_us(void){return 0;}
static int b04_t04r_thread_tick(uint64_t *t){(void)t;return 0;}
static uint32_t b04_t26_ld32(volatile uint32_t *p){return *p;}
static void b04_t26_st32(volatile uint32_t *p,uint32_t v){*p=v;}
/* Ownership fixture only. Actual index contents are compared by the NRO. */
static int npa_index_build(B04NpaArchive *a,int priv){
    assert(priv && a->count==1 && a->dir);
    if(oom)return 0;
    a->entries=calloc(1,sizeof(*a->entries));a->slots=calloc(64,sizeof(*a->slots));
    assert(a->entries && a->slots);
    a->slots[1]=1;a->slot_mask=63;
    return 1;
}
static unsigned s8_mode=1, locked, generation, stop, reads, short_read, stale_publish;
static uint32_t npa_u32(const uint8_t *p){uint32_t x;memcpy(&x,p,4);return x;}
static void t27_ram_acquire(void){assert(!locked);locked=1;}
static void t27_ram_release(void){assert(locked);locked=0;}
static int t27_ram_stop_get(void){return stop;}
static unsigned t27_source_generation_locked(uint64_t k){assert(locked && k);return generation;}
static void t27_preload_close_payload_file(void){assert(!locked);}
static void t27_npa_add64(volatile uint64_t *p,uint64_t n){*p+=n;}
static size_t t27_preload_read_whole(const char *path,uint64_t off,void *dst,size_t len){
    assert(!locked);
    ++reads;
    FILE *f=fopen(path,"rb");if(!f)return 0;
    assert(fseek(f,(long)off,SEEK_SET)==0);
    size_t n=fread(dst,1,len,f);fclose(f);
    if(stale_publish && off)generation=7;
    return short_read && off && n ? n-1:n;
}
#include "s8_directory.inc"

static int take(const char *p,B04NpaArchive *arc){
    S10Measure m={0};
    S10Index x={0};
    int ok=s8_take(p,arc,&x,&m);
    if(!ok)assert(!x.entries && !x.slots);
    s10_free(&x);
    return ok;
}
int main(void){
    assert(!s10_name_fits(17u,0u));
    assert(!s10_name_fits(16u,1u));
    assert(!s10_name_fits(18u,2u));
    assert(!s10_name_fits(48u,UINT32_MAX));
    assert(s10_name_fits(18u,1u) && s10_name_fits(19u,2u));
    const char *p="s8_fixture.npa";
    FILE *f=fopen(p,"wbx");assert(f);
    uint8_t h[41]={'N','P','A',1}, data[24]={7,8,9};
    h[7]=4; h[11]=7; h[15]=1; h[17]=1; h[37]=24;
    assert(fwrite(h,1,sizeof h,f)==sizeof h && fwrite(data,1,sizeof data,f)==sizeof data);
    fclose(f);
    B04NpaArchive dst={0};
    s8_mode=0;s8_note(p,1);s8_stage();assert(s8_pending_n==0 && !reads);
    s8_mode=1;s8_note("wrong.ext",2);assert(!s8_pending_n);
    s8_note(p,1);s8_note(p,1);assert(s8_pending_n==1);
    stop=1;s8_stage();assert(!reads);stop=0;
    generation=4;s8_stage();assert(!reads);generation=0;
    short_read=1;s8_stage();assert(!s8_held && !s8_published);short_read=0;
    stale_publish=1;s8_stage();assert(!s8_held && !s8_published);generation=0;stale_publish=0;
    s8_stage();assert(s8_held==24 && s8_published==1);
    assert(!take("different.npa",&dst) && !dst.dir);
    generation=1;assert(!take(p,&dst) && !dst.dir && !s8_held);generation=0;
    s8_stage();assert(take(p,&dst) && dst.dir_size==24 && dst.count==1 && dst.key==28);
    assert(!memcmp(dst.dir,data,sizeof data));free(dst.dir);dst.dir=NULL;
    assert(!take(p,&dst) && !s8_held);
    s8_stage();f=fopen(p,"ab");assert(f);fputc(1,f);fclose(f);
    assert(!take(p,&dst) && !dst.dir && !s8_held);
    s10_mode=S10_VERIFY;
    S10Measure m={0};S10Index x={0};
    s8_stage();assert(s8_pending[0].idx.entries);
    assert(s8_take(p,&dst,&x,&m) && x.entries && !s8_pending[0].idx.entries);
    assert(npa_index_build(&dst,1));s10_finish_index(&dst,&x,&m);
    assert(m.checked && !m.bad && !x.entries);
    free(dst.entries);free(dst.slots);free(dst.dir);memset(&dst,0,sizeof dst);
    s8_stage();assert(s8_take(p,&dst,&x,&m) && npa_index_build(&dst,1));
    dst.slots[1]=2;s10_finish_index(&dst,&x,&m);assert(m.bad);
    free(dst.entries);free(dst.slots);free(dst.dir);memset(&dst,0,sizeof dst);
    s8_stage();generation=1;assert(!take(p,&dst) && !s8_pending[0].idx.entries);generation=0;
    oom=1;s8_stage();assert(!s8_pending[0].idx.entries && take(p,&dst));oom=0;
    free(dst.dir);dst.dir=NULL;
    uint32_t old=s10_reserved;s10_reserved=S10_LIMIT;
    s8_stage();assert(!s8_pending[0].idx.entries && take(p,&dst));s10_reserved=old;
    free(dst.dir);dst.dir=NULL;
    s8_stage();assert(s8_held==24 && s8_pending[0].idx.entries);
    s8_seal();s8_seal();assert(!s8_held && !s8_pending[0].idx.entries);
    s8_stage();assert(!take(p,&dst) && !locked && s8_invalid==3 && s8_used==5);
    printf("S8_DIR PASS published=%llu used=%llu invalid=%llu bytes=%llu held=%u\n",
        (unsigned long long)s8_published,(unsigned long long)s8_used,
        (unsigned long long)s8_invalid,(unsigned long long)s8_bytes,s8_held);
    return 0;
}
