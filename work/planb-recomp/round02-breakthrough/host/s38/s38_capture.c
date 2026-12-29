#include "s38_capture.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

int s38_capture_begin(S38Capture *c, S38Row *storage, uint32_t cap,
                      uint32_t abi, uint32_t bytes, const uint8_t digest[32],
                      uint64_t generation)
{
    if (!c) return 0;
    memset(c, 0, sizeof *c);
    if (!storage || !cap || cap>262144u || !abi || !bytes || bytes>16777216u ||
        !digest || !generation) return 0;
    c->rows=storage; c->capacity=cap; c->abi=abi; c->size=bytes;
    c->generation=generation;
    memcpy(c->digest,digest,32);
    c->valid=1;
    return 1;
}

void s38_capture_note(S38Capture *c, uint64_t before, uint64_t after, const S38Row *r)
{
    if (!c || !c->valid) return;
    if (!r || before!=c->generation || before!=after || c->used>=c->capacity ||
        r->kind<1 || r->kind>4 || r->context>65535u || r->start>=r->stop ||
        r->stop>r->limit || r->limit>c->size) {
        c->valid=0;
        return;
    }
    c->rows[c->used++]=*r;
}

static int cmp_key(const void *a, const void *b)
{
    const S38Row *x=a,*y=b;
    if (x->kind!=y->kind) return x->kind<y->kind ? -1:1;
    if (x->start!=y->start) return x->start<y->start ? -1:1;
    if (x->limit!=y->limit) return x->limit<y->limit ? -1:1;
    return (x->context>y->context)-(x->context<y->context);
}

uint32_t s38_capture_export(S38Capture *c, uint64_t generation, char name[128])
{
    if (name) name[0]=0;
    if (!c || !c->valid) return 0;
    c->valid=0;
    if (!name || !c->used || generation!=c->generation) return 0;
    qsort(c->rows,c->used,sizeof *c->rows,cmp_key);
    uint32_t n=0;
    for (uint32_t i=0;i<c->used;++i) {
        const S38Row row=c->rows[i];
        if (n && !cmp_key(c->rows+n-1,&row)) {
            if (c->rows[n-1].stop!=row.stop || c->rows[n-1].result!=row.result)
                return 0;
        } else c->rows[n++]=row;
    }
    const char hex[]="0123456789abcdef";
    char hash[65];
    for(unsigned i=0;i<32;i++){
        hash[2*i]=hex[c->digest[i]>>4]; hash[2*i+1]=hex[c->digest[i]&15u];
    }
    hash[64]=0;
    char path[128];
    int len=snprintf(path,sizeof path,"s38-%" PRIu32 "-%" PRIu32 "-%s.csv",c->abi,c->size,hash);
    if(len<=0 || len>=(int)sizeof path) return 0;
    FILE *f=fopen(path,"wbx");
    if(!f) return 0;
    int ok=fputs("kind,start,limit,context,stop,result\n",f)>=0;
    for(uint32_t i=0;i<n && ok;i++){
        const S38Row *p=c->rows+i;
        ok=fprintf(f,"%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 "\n",
                   p->kind,p->start,p->limit,p->context,p->stop,p->result)>0;
    }
    if(fclose(f)!=0 || !ok) { (void)remove(path); return 0; }
    memcpy(name,path,(size_t)len+1);
    return n;
}
