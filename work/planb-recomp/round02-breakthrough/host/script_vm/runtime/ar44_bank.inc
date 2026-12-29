/* Include after ar44_expr.inc. The immutable bank stays live through worker
 * shutdown. Only the original evaluator sees the host or commits a write.
 * Nothing in this comparison changes the running parse result. */
#include <stdlib.h>
#include <stdio.h>
#ifdef _MSC_VER
#include <intrin.h>
static void ar44_atomic_add(uint32_t *p, uint32_t v)
{
    (void)_InterlockedExchangeAdd((volatile long *)p, (long)v);
}
static uint32_t ar44_atomic_load(const uint32_t *p)
{
    return (uint32_t)_InterlockedCompareExchange((volatile long *)p, 0, 0);
}
#else
static void ar44_atomic_add(uint32_t *p, uint32_t v)
{
    __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
}
static uint32_t ar44_atomic_load(const uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_RELAXED);
}
#endif
typedef struct {
    const uint8_t *index,*body;
    uint32_t count;
} Ar44Bank;
static Ar44Bank ar44_active;
static uint32_t ar44_queries,ar44_matches,ar44_bad,ar44_consumed;

static int ar44_cmp(const uint8_t *a,size_t na,const uint8_t *b,size_t nb) {
    int d=memcmp(a,b,na<nb?na:nb);
    return d ? d : (na>nb)-(na<nb);
}
static const uint8_t *ar44_key(const uint8_t *p) {
    return p+ar44_source_offset(ar44_le32(p+AR44_OFF_NODE_COUNT));
}
static int ar44_open_bank(Ar44Bank *out,const uint8_t *data,size_t len,
                          const uint8_t source[32]) {
    if (!data || !out || !source || len<48 || memcmp(data,"AB44",4) ||
        ar44_le32(data+4)!=1 || memcmp(data+16,source,32)) return 0;
    uint32_t n=ar44_le32(data+8),bytes=ar44_le32(data+12);
    if (!n || n>131072 || bytes>32u*1024*1024 || 48ull+8ull*n+bytes!=len) return 0;
    Ar44Bank a={data+48,data+48+8*n,n};
    uint32_t next=0;
    const uint8_t *prev=NULL;
    for (uint32_t i=0;i<n;i++){
        const uint8_t *row=a.index+8*i;
        uint32_t size=ar44_le32(row+4);
        if (ar44_le32(row)!=next || size>bytes-next) return 0;
        const uint8_t *p=a.body+next;
        if (ar44_expr_plan_validate(p,size,NULL)!=AR44_EXPR_PLAN_OK) return 0;
        if (prev && ar44_cmp(ar44_key(prev),ar44_le32(prev+24),
                            ar44_key(p),ar44_le32(p+24))>=0) return 0;
        prev=p; next+=size;
    }
    if (next!=bytes) return 0;
    *out=a;
    return 1;
}
static const uint8_t *ar44_lookup(const Ar44Bank *a,const char *key,size_t len){
    uint32_t l=0,r=a->count;
    while (l<r){
        uint32_t mid=l+(r-l)/2;
        const uint8_t *p=a->body+ar44_le32(a->index+8*mid);
        int d=ar44_cmp((const uint8_t *)key,len,ar44_key(p),ar44_le32(p+24));
        if (!d) return p;
        if (d<0) r=mid; else l=mid+1;
    }
    return NULL;
}
static int ar44_same(const uint8_t *p,const FeParser *a,const FeParsedStmt *st){
    if (a->node_count!=ar44_le32(p+20) || (unsigned)st->action!=ar44_le32(p+28) ||
        st->rhs!=ar44_le32(p+32) || st->target_off!=ar44_le32(p+36) ||
        st->target_len!=ar44_le32(p+40) ||
        (st->target_node==UINT32_MAX ? 0u : st->target_node+1u)!=ar44_le32(p+44)) return 0;
    for (uint32_t i=0;i<a->node_count;i++){
        const FeNode *node=a->nodes+i;
        const uint8_t *q=p+56+32*i;
        uint64_t bits;
        memcpy(&bits,&node->number,8);
        if (node->kind!=q[0] || node->op!=q[1] ||
            node->a!=ar44_le32(q+4) || node->b!=ar44_le32(q+8) ||
            node->c!=ar44_le32(q+12) || node->off!=ar44_le32(q+16) ||
            node->len!=ar44_le32(q+20) || bits!=ar44_le64(q+24)) return 0;
    }
    return 1;
}
static void ar44_shadow(const FeParser *p,const FeParsedStmt *s){
    if (!ar44_active.count) return;
    ar44_atomic_add(&ar44_queries,1u);
    const uint8_t *hit=ar44_lookup(&ar44_active,p->src,p->len);
    if (!hit) return;
    ar44_atomic_add(ar44_same(hit,p,s)?&ar44_matches:&ar44_bad,1u);
}
/* One call before launching workers, no hot replacement or teardown races. */
int ar44_shadow_load(const char *path,const uint8_t expected[32]){
    if (!path || !expected || ar44_active.count) return 0;
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    long n=fseek(f,0,SEEK_END)?-1:ftell(f);
    int ok=0;
    if (n>=48 && n<=34*1024*1024 && !fseek(f,0,SEEK_SET)){
        uint8_t *buf=malloc((size_t)n);
        if(buf && fread(buf,1,(size_t)n,f)==(size_t)n)
            ok=ar44_open_bank(&ar44_active,buf,(size_t)n,expected);
        if(!ok)free(buf);
    }
    fclose(f);
    return ok;
}
void ar44_shadow_report(char *dst,size_t size){
    snprintf(dst,size,"AR44_BANK rows=%u queries=%u match=%u bad=%u consumed=%u",ar44_active.count,
        ar44_atomic_load(&ar44_queries),
        ar44_atomic_load(&ar44_matches),
        ar44_atomic_load(&ar44_bad),
        ar44_atomic_load(&ar44_consumed));
}
