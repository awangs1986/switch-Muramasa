/* Optional Win64-only evidence. Hash every byte of a published guest
 * canvas BEFORE the host window or cursor. A sparse grid, the publishing
 * thread and the current gate label are independent alignment hints.
 * Never align on the full-image SHA. No pixel buffers escape the call.
 * Only request on bounded, windowless correctness runs. */
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
extern volatile uint32_t b04_diag_gate_sets;
enum { T14_DIGEST_LIMIT=4096 };
typedef struct {
    unsigned present,tid,gate,grid,gate_end;
    uint8_t sha[32];
} T14CanvasDigest;
static struct {
    SRWLOCK lock;
    BCRYPT_ALG_HANDLE provider;
    unsigned asked,errors,last,sealed,after;
    T14CanvasDigest rows[T14_DIGEST_LIMIT];
} t14_digests;

static void t14_digest_begin(void)
{
    const char *v=getenv("B04_T14_BGRA");
    const char *window=getenv("B04_WINDOW");
    if (!v || strcmp(v,"1") || !window || strcmp(window,"0") ||
        !b04_bounded_host_smoke(NULL,NULL)) return;
    InitializeSRWLock(&t14_digests.lock);
    t14_digests.asked=1;
    if (BCryptOpenAlgorithmProvider(&t14_digests.provider,BCRYPT_SHA256_ALGORITHM,
                                    NULL,0)<0)
        ++t14_digests.errors;
}

static uint32_t t14_digest_grid(const uint8_t *data)
{
    uint32_t h=2166136261u;
    for (unsigned y=0;y<576u;y+=18u) {
        const uint8_t *row=data+4096u*y;
        for (unsigned x=0;x<1024u;x+=16u) {
            uint32_t v;
            memcpy(&v,row+4u*x,4u);
            h=(h^v)*16777619u;
            h^=h>>15;
        }
    }
    return h?h:1u;
}

static void t14_digest_record(const uint8_t *data,uint32_t w,uint32_t h,
                              uint32_t pitch,uint32_t seq)
{
    /* Called with the same lock that protects the host geometry sample. */
    if (t14_digests.sealed) {++t14_digests.after;return;}
    if (!t14_digests.provider || !data || w!=1024u || h!=576u || pitch!=4096u ||
        !seq || seq>T14_DIGEST_LIMIT || t14_digests.rows[seq-1u].present) {
        ++t14_digests.errors;
    } else {
        T14CanvasDigest *r=&t14_digests.rows[seq-1u];
        BCRYPT_HASH_HANDLE hash=NULL;
        r->gate=b04_diag_gate_sets;
        r->tid=(unsigned)b04_thread_id;
        r->grid=t14_digest_grid(data);
        if (BCryptCreateHash(t14_digests.provider,&hash,NULL,0,NULL,0,0)<0 ||
            BCryptHashData(hash,(PUCHAR)data,2359296u,0)<0 ||
            BCryptFinishHash(hash,r->sha,32,0)<0 ||
            t14_digest_grid(data)!=r->grid)
            ++t14_digests.errors;
        r->gate_end=b04_diag_gate_sets;
        if (hash) BCryptDestroyHash(hash);
        r->present=1;
        if (seq>t14_digests.last) t14_digests.last=seq;
    }
}

/* The bounded host can still deliver callbacks after probe_run returns.
 * Snapshot the independently maintained geometry counters and seal the
 * digest series at a single instant. Do not suspend the worker or change
 * what it renders. Subsequent notifications are counted separately. */
void b04_t14_capture_cut(unsigned *count,unsigned *invalid)
{
    if (t14_digests.asked) AcquireSRWLockExclusive(&t14_digests.lock);
    *count=t14_cached.canvases;
    *invalid=t14_cached.invalid_canvases;
    if (t14_digests.asked) {
        t14_digests.sealed=1;
        ReleaseSRWLockExclusive(&t14_digests.lock);
    }
}

static void t14_digest_end(void)
{
    if (!t14_digests.asked) return;
    AcquireSRWLockExclusive(&t14_digests.lock);
    if (!t14_digests.sealed) ++t14_digests.errors;
    if (t14_digests.provider) {
        BCryptCloseAlgorithmProvider(t14_digests.provider,0);
        t14_digests.provider=NULL;
    }
    ReleaseSRWLockExclusive(&t14_digests.lock);
    for (unsigned i=0;i<t14_digests.last;++i) {
        const T14CanvasDigest *r=&t14_digests.rows[i];
        if (!r->present) {++t14_digests.errors;continue;}
        static const char hex[]="0123456789abcdef";
        char digest[65];
        for (unsigned k=0;k<32;++k) {
            digest[2*k]=hex[r->sha[k]>>4];
            digest[2*k+1]=hex[r->sha[k]&15u];
        }
        digest[64]=0;
        fprintf(stderr,"T14_BGRA seq=%u tid=%u gate=%u end=%u grid=%08x sha=%s\n",
                i+1,r->tid,r->gate,r->gate_end,r->grid,digest);
    }
    fprintf(stderr,"T14_BGRA_END rows=%u bytes=2359296 errors=%u\n",
            t14_digests.last,t14_digests.errors);
    AcquireSRWLockExclusive(&t14_digests.lock);
    fprintf(stderr,"T14_BGRA_LATE after=%u total=%u invalid=%u\n",
            t14_digests.after,t14_cached.canvases,t14_cached.invalid_canvases);
    ReleaseSRWLockExclusive(&t14_digests.lock);
}
