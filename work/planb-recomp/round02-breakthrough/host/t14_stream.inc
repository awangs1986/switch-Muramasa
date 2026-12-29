/* 465851 (clipped row), 464F9E (pattern) and 467658 (rounded
 * texture). In each case stop BEFORE the last 64-byte block. The
 * original final iteration rewrites all live counters, flags and MMX
 * registers. Smaller groups and trailing bytes remain lifted. */
#include "t14_stream.h"
unsigned b04_t14_stream;
static volatile uint32_t stream_calls[3],stream_skip,stream_alias,stream_nobuf;
static volatile uint32_t stream_checked,stream_bad;
static volatile uint64_t stream_bytes,stream_verified_bytes;

typedef struct {
    uint8_t *dst,*expected;
    uint32_t len,kind,src_end,dst_end,si,di,dx,sp,ret;
    uint64_t terminal[8];
} T14StreamCheck;
static T14StreamCheck stream_verify[B04_LIVE_MAX];

static void t14_stream_abandon(unsigned t)
{
    if (t>=B04_LIVE_MAX) return;
    T14StreamCheck *r=&stream_verify[t];
    if (!r->expected) return;
    free(r->expected);
    r->expected=NULL;
    b04_p2_atomic_add(&stream_bad,1u);
}

void b04_t14_stream_begin(unsigned kind)
{
    int copy=kind!=1u;
    uint32_t n=t14_stream_bytes(g_eax,g_ebx,g_ecx,copy);
    unsigned t=(unsigned)b04_thread_id;
    if (!n || t>=B04_LIVE_MAX || kind>=3u || g_pc || !t13_fast_ok() ||
        obj_watch_on || b04_p2_atomic_add(&stream_bad,0)) {
        b04_p2_atomic_add(&stream_skip,1u);return;
    }
    /* Both ranges belong to live guest heap allocations. Their checked
     * views end at this call. Page boundaries are not allocation bounds. */
    uint8_t *dst=t08_heap_span(g_ebx,n,NULL);
    const uint8_t *src=copy?t08_heap_span(g_ecx,n,NULL):NULL;
    if (!dst || (copy && !src)) {
        b04_p2_atomic_add(&stream_skip,1u);return;
    }
    if (copy && !t14_stream_disjoint(src,dst,n)) {
        b04_p2_atomic_add(&stream_alias,1u);return;
    }
    if (b04_t14_stream==T14_ADD_VERIFY) {
        T14StreamCheck *r=&stream_verify[t];
        if (r->expected) {b04_p2_atomic_add(&stream_bad,1u);return;}
        uint8_t *scratch=(uint8_t*)malloc(n);
        if (!scratch) {b04_p2_atomic_add(&stream_nobuf,1u);return;}
        r->kind=kind;r->len=n;r->dst=dst;r->expected=scratch;
        r->dst_end=g_ebx+n;r->src_end=g_ecx+(copy?n:0u);
        r->si=g_esi;r->di=g_edi;r->dx=g_edx;r->sp=g_esp;r->ret=g_expected_ret;
        /* Exercise the same prefix as native mode and preserve a literal
         * last group. The real guest writes the visible destination. */
        t14_stream_write(scratch,src,n-64u,mm0);
        if (copy) memcpy(r->terminal,src+n-64u,64u);
        else memcpy(r->terminal,B04_CPU->r_mm,64u);
        for (unsigned i=0;i<8u;++i) {
            uint64_t q=copy?r->terminal[i]:mm0;
            memcpy(scratch+n-64u+8u*i,&q,8u);
        }
    } else {
        t14_stream_write(dst,src,n-64u,mm0);
        if (copy) g_ecx+=n-64u;
        g_ebx+=n-64u;
        g_eax=1u;
    }
    b04_p2_atomic_add(&stream_calls[kind],1u);
    t08_add(&stream_bytes,n-64u);
}

void b04_t14_stream_end(unsigned kind)
{
    unsigned t=(unsigned)b04_thread_id;
    if (t>=B04_LIVE_MAX) return;
    T14StreamCheck *r=&stream_verify[t];
    if (!r->expected) return;
    if (kind!=r->kind || g_eax || g_ebx!=r->dst_end || g_ecx!=r->src_end ||
        g_esi!=r->si || g_edi!=r->di || g_edx!=r->dx || g_esp!=r->sp ||
        g_expected_ret!=r->ret || g_pc || memcmp(B04_CPU->r_mm,r->terminal,64u) ||
        memcmp(r->expected,r->dst,r->len))
        b04_p2_atomic_add(&stream_bad,1u);
    else t08_add(&stream_verified_bytes,r->len);
    b04_p2_atomic_add(&stream_checked,1u);
    free(r->expected);r->expected=NULL;
}
static void t14_stream_report(void)
{
    if (!b04_t14_stream) return;
    char line[284];
    snprintf(line,sizeof(line),"T14_STREAM mode=%u rows=%u fill=%u copy=%u native_bytes=%llu "
        "checked=%u compared=%llu skip=%u alias=%u nomem=%u bad=%u",
        b04_t14_stream,b04_p2_atomic_add(&stream_calls[0],0),
        b04_p2_atomic_add(&stream_calls[1],0),b04_p2_atomic_add(&stream_calls[2],0),
        (unsigned long long)t08_add(&stream_bytes,0),
        b04_p2_atomic_add(&stream_checked,0),(unsigned long long)t08_add(&stream_verified_bytes,0),
        b04_p2_atomic_add(&stream_skip,0),b04_p2_atomic_add(&stream_alias,0),
        b04_p2_atomic_add(&stream_nobuf,0),b04_p2_atomic_add(&stream_bad,0));
    t08_emit(line);
}
