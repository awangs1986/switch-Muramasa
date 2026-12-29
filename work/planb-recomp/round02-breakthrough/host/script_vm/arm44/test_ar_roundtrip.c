#include "ar_bridge.h"
#include <stdio.h>
#include <assert.h>
#include <string.h>
static unsigned events;
static int receive(void *unused,const ArRequest *r,ArValue *v){
    (void)unused; (void)v;
    assert(r->seq==events+1 && r->kind==AR_INVOKE);
    switch(events++){
        case 0: assert(r->name.n==4 && !memcmp(r->name.p,"Fade",4) &&
            r->argc==1 && r->args[0].type==AR_INT && r->args[0].i==7); return AR_DONE;
        case 1: assert(r->name.n==4 && !memcmp(r->name.p,"Wait",4) &&
            r->argc==1 && r->args[0].type==AR_INT && r->args[0].i==30); return AR_PENDING;
        case 2: assert(r->name.n==7 && !memcmp(r->name.p,"WaitKey",7) && r->argc==0);return AR_PENDING;
        default: assert(0); return AR_UNKNOWN;
    }
}
#define B(x,k) {{(const uint8_t *)x,sizeof(x)-1},AR_INVOKE,k,k,receive,NULL}
int main(int argc,char **argv){
    static uint8_t buf[65536],sha[32];
    static ArVm vm;
    static const ArBinding b[]={B("Fade",1),B("Wait",1),B("WaitKey",0)};
    ArBridge br;
    ArProgram p;
    assert(argc==3);
    FILE *f=fopen(argv[1],"rb");
    assert(f);
    size_t sz=fread(buf,1,sizeof buf,f);assert(sz>=80 && sz<sizeof buf);fclose(f);
    f=fopen(argv[2],"rb");assert(f && fread(sha,1,32,f)==32);fclose(f);
    for(size_t i=0;i<sz;++i) assert(ar_open(&p,buf,i,sha,936)==AR_REFUSED);
    sha[0]^=1;assert(ar_open(&p,buf,sz,sha,936)==AR_REFUSED);sha[0]^=1;
    assert(ar_open(&p,buf,sz,sha,932)==AR_REFUSED);
    uint8_t saved=buf[64];
    buf[64]=AR_DROP;assert(ar_open(&p,buf,sz,sha,936)==AR_REFUSED);
    buf[64]=255;assert(ar_open(&p,buf,sz,sha,936)==AR_REFUSED);buf[64]=saved;
    assert(ar_open(&p,buf,sz,sha,936)==AR_DONE);
    assert(ar_preflight(&p,b,2)==AR_REFUSED && !events);
    assert(ar_preflight(&p,b,3)==AR_DONE && !events);
    assert(ar_bridge_init(&br,b,3,10,20,3)==AR_DONE);
    assert(ar_init(&vm,&p,ar_dispatch,&br,10,20,3)==AR_DONE);
    assert(ar_run(&vm,4,100)==AR_REFUSED && !events);
    for(unsigned i=0;i<256;i++){
        int rc=ar_run(&vm,3,1);
        if(rc==AR_DONE) break;
        if(rc==AR_SLICE) continue;
        assert(rc==AR_PENDING);
        uint64_t steps=vm.steps,seq=vm.seq;
        assert(ar_run(&vm,3,4)==AR_PENDING && vm.steps==steps && vm.seq==seq);
        assert(ar_ack(&vm,3,10,19,seq,AR_DONE,(ArValue){0})==AR_STALE);
        assert(ar_ack(&vm,3,10,20,seq,AR_DONE,(ArValue){0})==AR_DONE);
        assert(ar_ack(&vm,3,10,20,seq,AR_DONE,(ArValue){0})==AR_STALE);
    }
    assert(vm.status==AR_DONE && events==3 && !vm.depth && !vm.sp);
    printf("roundtrip ok steps=%llu calls=%u waits=2 truncated=%zu\n",(unsigned long long)vm.steps,events,sz);
    return 0;
}
