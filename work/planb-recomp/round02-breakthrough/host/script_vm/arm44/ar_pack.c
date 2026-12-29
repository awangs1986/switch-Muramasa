#include "ar44.h"
#include <stdlib.h>
#include <string.h>

/* Read-only views into an independently identity-checked immutable image.
   Never cast an unaligned byte stream to a struct. */
static uint32_t word(const uint8_t *p) {
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
ArInst ar_fetch(const ArProgram *p, uint32_t pc) {
    if (!p || !p->code || pc >= p->count) return (ArInst){UINT32_MAX,0,0,0};
    const uint8_t *b = p->code + 16ull*pc;
    return (ArInst){word(b),word(b+4),word(b+8),word(b+12)};
}
ArSpan ar_span(const ArProgram *p, uint32_t off) {
    if (!p || !p->pool || off > p->bytes || p->bytes-off < 4) return (ArSpan){0};
    uint32_t n = word(p->pool+off);
    if (n > p->bytes-off-4) return (ArSpan){0};
    return (ArSpan){p->pool+off+4,n};
}

typedef struct { uint32_t root; uint16_t depth,arity; } Site;
static int edge(Site *map,uint32_t *q,uint32_t *end,uint32_t n,
                uint32_t pc,uint32_t root,uint32_t depth) {
    if (pc >= n || depth > AR_STACK) return 0;
    Site *s=map+pc;
    if (s->root) return s->root==root && s->depth==depth;
    s->root=root;
    s->depth=(uint16_t)depth;
    q[(*end)++]=pc;
    return 1;
}

/* Each PC belongs to one frame and must have one consistent incoming stack
   height. Include every declared call target, even in cold branches. */
static int verify(const ArProgram *p,Site *map,uint32_t *queue,uint8_t *starts) {
    uint32_t n=p->count,end=0;
    for (uint32_t i=0;i<p->bytes;) {
        ArSpan s=ar_span(p,i);
        if (!s.p || memchr(s.p,0,s.n)) return 0;
        starts[i/8] |= (uint8_t)(1u<<(i%8));
        i+=4+s.n;
    }
    if (!edge(map,queue,&end,n,0,1,0)) return 0;
    for (uint32_t i=0;i<n;++i) {
        ArInst x=ar_fetch(p,i);
        if (x.src>p->len || x.op>AR_MARK) return 0;
        if (x.op!=AR_CONST && x.op!=AR_FUNC && x.op!=AR_CALL && x.b) return 0;
        switch(x.op) {
        case AR_CONST: break;
        case AR_LOAD: case AR_STORE: case AR_MARK: case AR_STRING: case AR_CALL:
            if (x.a>=p->bytes || !(starts[x.a/8] & (1u<<(x.a%8))) ||
                (x.op!=AR_STRING && !ar_span(p,x.a).n) || x.b>AR_LOCALS) return 0;
            break;
        case AR_JMP: case AR_JZ: if (x.a>=n) return 0; break;
        case AR_LOCAL: case AR_SETLOCAL: if (x.a>=AR_LOCALS) return 0; break;
        case AR_FUNC:
            if (!x.a || x.b>AR_LOCALS || !edge(map,queue,&end,n,x.a,x.a+1,0)) return 0;
            if (map[x.a].arity && map[x.a].arity!=x.b+1) return 0;
            map[x.a].arity=(uint16_t)(x.b+1);
            break;
        default: if (x.a) return 0;
        }
    }
    for (uint32_t i=0;i<end;++i) {
        uint32_t pc=queue[i],h=map[pc].depth,r=map[pc].root;
        ArInst x=ar_fetch(p,pc);
        uint32_t pop=0,push=0;
        switch (x.op) {
        case AR_HALT: if (r!=1 || h) return 0; continue;
        case AR_RET: if (r==1 || h!=1) return 0; continue;
        case AR_STORE: case AR_DROP: case AR_JZ: case AR_SETLOCAL: pop=1; break;
        case AR_NEG: case AR_BOOL: case AR_NOT: pop=push=1; break;
        case AR_CONST: case AR_STRING: case AR_LOCAL: case AR_LOAD: push=1; break;
        case AR_FUNC: case AR_CALL: pop=x.b; push=1; break;
        case AR_MARK: case AR_JMP: break;
        default: pop=2; push=1;
        }
        if (h<pop) return 0;
        h=h-pop+push;
        if ((x.op==AR_JMP || x.op==AR_JZ) && !edge(map,queue,&end,n,x.a,r,h)) return 0;
        if (x.op!=AR_JMP && !edge(map,queue,&end,n,pc+1,r,h)) return 0;
    }
    return 1;
}

int ar_open(ArProgram *out,const void *data,size_t size,const uint8_t sha[32],uint32_t enc) {
    const uint8_t *b=data;
    if (!out) return AR_REFUSED;
    *out=(ArProgram){0};
    if (!b || !sha || size<64 || memcmp(b,"AR44",4) || word(b+4)!=1 ||
        (enc!=936 && enc!=932) || word(b+8)!=enc || word(b+24) || word(b+28) ||
        memcmp(b+32,sha,32)) return AR_REFUSED;
    uint32_t n=word(b+16),bytes=word(b+20);
    if (!n || n>1048576 || bytes>64u*1024*1024 || 64+16ull*n+bytes!=size) return AR_REFUSED;
    ArProgram p={b+64,b+64+16ull*n,n,bytes,word(b+12),enc};
    Site *map=calloc(n,sizeof *map);
    uint32_t *q=malloc(n*sizeof *q);
    uint8_t *starts=calloc(1+bytes/8,1);
    int ok=map && q && starts && verify(&p,map,q,starts);
    free(map); free(q); free(starts);
    if (!ok) return AR_REFUSED;
    *out=p;
    return AR_DONE;
}
