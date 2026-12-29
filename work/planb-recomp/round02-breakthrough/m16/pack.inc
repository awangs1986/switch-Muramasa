/* M16 read-only cache. No addresses or native structs in the disk format.
 * Metadata is immutable from mount until process exit. */
enum { M16_MAX=16u<<20, M16_WORDS=4096u*256u, M16_HEAD=28, M16_REC=40 };
enum { M16_OFF, M16_PROFILE, M16_CAPTURE, M16_VERIFY, M16_IMAGES, M16_SCRIPT, M16_ON, M16_PREFETCH, M16_INDEX };
int b04_m16_mode;
typedef struct {
    uint32_t key,n,w,h,fmt,offset,stored,codec,crc,encoded_crc;
} M16Entry;
typedef struct {
    uint8_t *bytes; /* original encoded source followed by decoded pixels */
    unsigned index;
    /* prefetch load telemetry copied when the main thread consumes the slot */
    uint32_t read_us, dec_us;
    uint64_t ld0, ld1;
} M16Blob;

typedef struct {
    uint64_t t_req, t_ld0, t_ld1, t_f0, t_f1;
    uint32_t kind, result, index, key, n, w, h, fmt, codec, pref;
    uint32_t read_us, dec_us;
} M16TraceRec;

enum { M16_TR_N = 256 };

typedef struct {
    M16TraceRec rec[M16_TR_N];
    uint32_t head, tail, drops;
    volatile uint32_t lock;
} M16TraceRing;
static struct {
    char path[768];
    uint8_t *index;
    uint32_t index_len;
    volatile uint32_t initialized, capture_bytes, capped, invalid;
    volatile uint32_t idx_files, idx_hit, idx_checked, idx_us;
    uint8_t *table;
    uint32_t count, start;
    volatile uint32_t classified, class_check;
    volatile uint32_t bad, hit, miss, checked, captured, rejected, token_hit, token_check;
    volatile uint32_t word_hit, word_check, copied, scan_us, eval_us, scan_n, eval_n;
    volatile uint32_t image_us, image_n, npa_us, npa_n, load_us, mount_us;
    volatile uint32_t fill_n, fill_us, trace_on;
    volatile uint32_t stop, request, state, ready_n, prefetched;
    M16Blob slot;
    volatile uint32_t running;
#ifdef __SWITCH__
    Thread thread;
#else
    HANDLE thread;
    const char *capture_dir;
    FILE *tokens;
#endif
} m16;
#define M16_ADD(k,v) b04_p2_atomic_add(&m16.k,(uint32_t)(v))
#define M16_GET(k) b04_atomic_load_u32(&m16.k)

/* M17-0 diagnostic trace: optional, bounded RAM ring; drained only by the
 * monitor/exit caller of b04_m16_report so guest threads never touch the SD. */
static M16TraceRing m16tr;

#ifdef _MSC_VER
static void m16_trace_lock(void)
{
    while (InterlockedExchange((volatile LONG *)&m16tr.lock, 1L) != 0L) {
        Sleep(0);
    }
}
static void m16_trace_unlock(void)
{
    InterlockedExchange((volatile LONG *)&m16tr.lock, 0L);
}
#else
static void m16_trace_lock(void)
{
    unsigned spins = 0u;
    while (__atomic_exchange_n(&m16tr.lock, 1u, __ATOMIC_ACQUIRE)) {
        unsigned n = ++spins;
#ifdef __SWITCH__
        if (n <= 32u) __asm__ __volatile__("yield" ::: "memory");
        else svcSleepThread(0);
#else
        (void)n;
#endif
    }
}
static void m16_trace_unlock(void)
{
    __atomic_store_n(&m16tr.lock, 0u, __ATOMIC_RELEASE);
}
#endif
static void m16_trace_push(uint32_t kind, uint32_t result,
                           uint32_t index, uint32_t key, uint32_t n,
                           uint32_t w, uint32_t h, uint32_t fmt, uint32_t codec,
                           uint32_t pref, uint64_t t_req, uint64_t t_ld0,
                           uint64_t t_ld1, uint64_t t_f0, uint64_t t_f1,
                           uint32_t read_us, uint32_t dec_us)
{
    M16TraceRec *r;
    if (!m16.trace_on) return;
    m16_trace_lock();
    if (m16tr.head - m16tr.tail >= (uint32_t)M16_TR_N) {
        m16tr.drops++;
        m16_trace_unlock();
        return;
    }
    r = &m16tr.rec[m16tr.head % (uint32_t)M16_TR_N];
    r->t_req = t_req; r->t_ld0 = t_ld0; r->t_ld1 = t_ld1;
    r->t_f0 = t_f0; r->t_f1 = t_f1;
    r->kind = kind; r->result = result; r->index = index; r->key = key;
    r->n = n; r->w = w; r->h = h; r->fmt = fmt; r->codec = codec;
    r->pref = pref; r->read_us = read_us; r->dec_us = dec_us;
    m16tr.head++;
    m16_trace_unlock();
}

static uint32_t m16_swap(volatile uint32_t *p,uint32_t v) {
#ifdef _MSC_VER
    return (uint32_t)InterlockedExchange((volatile LONG *)p,(LONG)v);
#else
    return __atomic_exchange_n(p,v,__ATOMIC_ACQ_REL);
#endif
}
static int m16_claim(volatile uint32_t *p,uint32_t from,uint32_t to) {
#ifdef _MSC_VER
    return (uint32_t)InterlockedCompareExchange((volatile LONG *)p,(LONG)to,(LONG)from)==from;
#else
    return __atomic_compare_exchange_n(p,&from,to,0,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED);
#endif
}

static uint32_t m16_u32(const uint8_t *p) {
    return p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static uint32_t m16_crc(const uint8_t *p,uint32_t n) {
    return (uint32_t)crc32(0L,p,n);
}
static M16Entry m16_entry(unsigned i) {
    const uint8_t *p=m16.table+i*M16_REC;
    M16Entry e={m16_u32(p),m16_u32(p+4),m16_u32(p+8),m16_u32(p+12),
        m16_u32(p+16),m16_u32(p+20),m16_u32(p+24),m16_u32(p+28),
        m16_u32(p+32),m16_u32(p+36)};
    return e;
}
static int m16_mount(void) {
    uint8_t head[M16_HEAD];
    FILE *f=fopen(m16.path,"rb");
    uint32_t count,len,data,at=0;
    int ok=0;
    if (!f) return 0;
    if (fread(head,1,sizeof head,f)!=sizeof head || memcmp(head,"M16PAK01",8) ||
        m16_crc(head,24)!=m16_u32(head+24)) goto done;
    count=m16_u32(head+8); len=m16_u32(head+12); data=m16_u32(head+16);
    if (count>4096 || len!=M16_WORDS+count*M16_REC || data>(512u<<20)-len-M16_HEAD) goto done;
    m16.table=malloc(len);
    if (!m16.table || fread(m16.table,1,len,f)!=len ||
        m16_crc(m16.table,len)!=m16_u32(head+20) ||
        fseek(f,0,SEEK_END) || ftell(f)!=(long)(M16_HEAD+len+data)) goto done;
    for (unsigned i=0;i<count;i++) {
        M16Entry e=m16_entry(i);
        if (e.offset!=at || e.n<12 || e.n>M16_MAX || !e.w || !e.h ||
            e.w>4096 || e.h>4096 || e.w*e.h>M16_MAX/4 ||
            (e.fmt!=1 && e.fmt!=0x101 && e.fmt!=7) ||
            e.codec>2 || !e.stored || e.stored>e.w*e.h*4u ||
            (!e.codec && e.stored!=e.w*e.h*4u) || e.n+e.stored>data-at) goto done;
        at+=e.n+e.stored;
    }
    if (at!=data) goto done;
    m16.start=M16_HEAD+len; m16.count=count;
    ok=1;
done:
    fclose(f);
    if (!ok) { free(m16.table); m16.table=NULL; }
    return ok;
}

/* Flat LZ4 block without a size prefix. All lengths bounded by M16_MAX. */
static int m16_length(const uint8_t **in,const uint8_t *end,uint32_t *n) {
    if (*n==15) {
        unsigned c;
        do {
            if (*in==end) return 0;
            c=*(*in)++;
            *n+=c;
            if (*n>M16_MAX) return 0;
        } while (c==255);
    }
    return 1;
}
static int m16_lz4(const uint8_t *in,unsigned size,uint8_t *out,unsigned raw) {
    const uint8_t *end=in+size;
    unsigned pos=0;
    while (in<end) {
        unsigned token=*in++;
        uint32_t lit=token>>4, match=token&15;
        if (!m16_length(&in,end,&lit) || lit>(unsigned)(end-in) || lit>raw-pos) return 0;
        memcpy(out+pos,in,lit); in+=lit; pos+=lit;
        if (in==end) return pos==raw;
        if (end-in<2) return 0;
        unsigned back=in[0]+256u*in[1]; in+=2;
        if (!back || back>pos || !m16_length(&in,end,&match) || match+4>raw-pos) return 0;
        for (unsigned k=0;k<match+4;k++,pos++) out[pos]=out[pos-back];
    }
    return 0;
}
typedef struct { uint32_t read_us, dec_us; } M16LoadTimes;
static uint8_t *m16_load(unsigned i, M16LoadTimes *lt) {
    M16Entry e=m16_entry(i);
    unsigned raw=e.w*e.h*4u;
    uint8_t *buf=malloc(e.n+raw), *tmp=NULL;
    FILE *f=NULL;
    int ok=0;
    uint64_t t0=b04_p2_now_us(), t_r=t0;
    if (lt) { lt->read_us=0; lt->dec_us=0; }
    if (!buf) return NULL;
    uint8_t *out=buf+e.n;
    tmp=e.codec?malloc(e.stored):out;
    if (!tmp) goto done;
    f=fopen(m16.path,"rb");
    if (!f || fseek(f,(long)(m16.start+e.offset),SEEK_SET) ||
        fread(buf,1,e.n,f)!=e.n || fread(tmp,1,e.stored,f)!=e.stored ||
        m16_crc(buf,e.n)!=e.key || m16_crc(tmp,e.stored)!=e.encoded_crc) goto done;
    t_r=b04_p2_now_us();
    if (e.codec==1 && !m16_lz4(tmp,e.stored,out,raw)) goto done;
    if (e.codec==2) {
        uLongf got=raw;
        if (uncompress(out,&got,tmp,e.stored)!=Z_OK || got!=raw) goto done;
    }
    ok=m16_crc(out,raw)==e.crc;
done:
    if (lt && t_r>=t0) { lt->read_us=(uint32_t)(t_r-t0); lt->dec_us=(uint32_t)(b04_p2_now_us()-t_r); }
    if (f) fclose(f);
    if (e.codec) free(tmp);
    if (!ok) { free(buf); return NULL; }
    return buf;
}

/* A single speculative request, latest wins. 0=empty, 1=owned, 2=ready.
 * Worker has private file handles and never calls guest code. */
#ifdef __SWITCH__
static unsigned char m16_stack[0x10000] __attribute__((aligned(4096)));
static void m16_worker(void *arg)
#else
static DWORD WINAPI m16_worker(void *arg)
#endif
{
    (void)arg;
    while (!M16_GET(stop)) {
        unsigned req=m16_swap(&m16.request,0);
        if (req && req<=m16.count && !M16_GET(bad)) {
            M16LoadTimes lt={0,0};
            uint64_t ld0=b04_p2_now_us();
            uint8_t *buf=m16_load(req-1,&lt);
            uint64_t ld1=b04_p2_now_us();
            if (!buf) continue;
            if (!M16_GET(request)) {
                if (m16_claim(&m16.state,0,1) || m16_claim(&m16.state,2,1)) {
                    free(m16.slot.bytes);
                    m16.slot.bytes=buf;
                    m16.slot.index=req-1;
                    m16.slot.read_us=lt.read_us;
                    m16.slot.dec_us=lt.dec_us;
                    m16.slot.ld0=ld0;
                    m16.slot.ld1=ld1;
                    M16_ADD(ready_n,1);
                    m16_swap(&m16.state,2);
                    continue;
                }
            }
            free(buf);
        }
#ifdef __SWITCH__
        svcSleepThread(10000000ULL);
#else
        Sleep(10);
#endif
    }
#ifndef __SWITCH__
    return 0;
#endif
}
static void m16_start(void) {
    if (!m16.count) return;
#ifdef __SWITCH__
    if (R_FAILED(threadCreate(&m16.thread,m16_worker,NULL,m16_stack,sizeof m16_stack,0x3B,-2))) return;
    if (R_FAILED(threadStart(&m16.thread))) { threadClose(&m16.thread); return; }
#else
    m16.thread=CreateThread(NULL,0,m16_worker,NULL,0,NULL);
    if (!m16.thread) return;
#endif
    m16_swap(&m16.running,1);
    m16_swap(&m16.request,1);
}
void b04_m16_shutdown(void) {
    if (!m16_swap(&m16.running,0)) return;
    m16_swap(&m16.stop,1);
#ifdef __SWITCH__
    threadWaitForExit(&m16.thread);
    threadClose(&m16.thread);
#else
    WaitForSingleObject(m16.thread,INFINITE);
    CloseHandle(m16.thread);
#endif
    if (m16_claim(&m16.state,2,1)) {
        free(m16.slot.bytes); m16.slot.bytes=NULL;
        m16_swap(&m16.state,0);
    }

}
typedef struct {
    uint32_t pref, read_us, dec_us;
    uint64_t ld0, ld1;
} M16GetInfo;
static uint8_t *m16_get(unsigned i, M16GetInfo *gi) {
    uint8_t *buf=NULL;
    if (gi) { gi->pref=0; gi->read_us=0; gi->dec_us=0; gi->ld0=0; gi->ld1=0; }
    if (m16_claim(&m16.state,2,1)) {
        if (m16.slot.index==i) {
            buf=m16.slot.bytes; m16.slot.bytes=NULL;
            if (gi) {
                gi->pref=1;
                gi->read_us=m16.slot.read_us;
                gi->dec_us=m16.slot.dec_us;
                gi->ld0=m16.slot.ld0;
                gi->ld1=m16.slot.ld1;
            }
            M16_ADD(prefetched,1);
        }
        m16_swap(&m16.state,buf?0:2);
    }
    if (M16_GET(running) && i+1<m16.count) m16_swap(&m16.request,i+2);
    if (buf) return buf;
    {
        M16LoadTimes lt={0,0};
        uint64_t t0=b04_p2_now_us();
        buf=m16_load(i,gi?&lt:NULL);
        if (gi) {
            gi->ld0=t0;
            gi->ld1=b04_p2_now_us();
            gi->read_us=lt.read_us;
            gi->dec_us=lt.dec_us;
        }
        return buf;
    }
}
