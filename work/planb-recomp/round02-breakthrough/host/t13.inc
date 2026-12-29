unsigned b04_t13_mode;
static volatile uint32_t t13_bounds,t13_bad,t13_edges,t13_matrix_n,t13_stack_n;
static volatile uint32_t t13_nss_fast,t13_nss_decline,t13_nss_diff;

uint8_t *b04_t13_generic(uint32_t va, unsigned width) { return b04_mem_ptr(va,width); }
void b04_t13_init(void)
{
    char mode[28]={0};
#ifdef __SWITCH__
    FILE *f=fopen("sdmc:/muramasa/b04-t13.txt","rb");
    if (f) { if (fscanf(f,"%27s",mode)!=1) mode[0]=0; fclose(f); }
#else
    const char *s=getenv("B04_T13");
    if (s && strlen(s)<sizeof(mode)) memcpy(mode,s,strlen(s)+1);
#endif
    if (!strcmp(mode,"all")) b04_t13_mode=15;
    if (!strcmp(mode,"verify")) b04_t13_mode=31;
    if (!strcmp(mode,"script")) b04_t13_mode=T13_STACK|T13_NSS;
    if (!strcmp(mode,"matrix")) b04_t13_mode=T13_MAT;
    if (!strcmp(mode,"edge")) b04_t13_mode=T13_EDGE;
    if (!strcmp(mode,"render")) b04_t13_mode=T13_MAT|T13_EDGE;
    if (!strcmp(mode,"stack")) b04_t13_mode=T13_STACK;
    if (!strcmp(mode,"nss")) b04_t13_mode=T13_NSS;
    if (b04_t13_mode&T13_STACK) b04_t08_flags|=T08_ABI;
}

static int t13_fast_ok(void)
{
    return !b04_mem_bookkeeping && !b04_pc_diag_active && !watch_active &&
           !startupinfo_watch_active;
}

T13Span b04_t13_stack(unsigned tid)
{
    T13Span s={0};
    if (!(b04_t13_mode&T13_STACK) || tid==0 || tid>=B04_LIVE_MAX || !t13_fast_ok()) return s;
    const T08Stack *t=&t08_stacks[tid];
    s.start=t->va; s.bytes=t->size; s.base=t->ptr;
    if (s.base && (b04_t13_mode&T13_VERIFY)) b04_p2_atomic_add(&t13_stack_n,1);
    return s;
}
T13Span b04_t13_matrix(uint32_t va)
{
    T13Span s={0};
    if (!(b04_t13_mode&T13_MAT) || !t13_fast_ok()) return s;
    s.start=va; s.bytes=128;
    s.base=t08_heap_span(va,s.bytes,NULL);
    if (s.base && (b04_t13_mode&T13_VERIFY)) b04_p2_atomic_add(&t13_matrix_n,1);
    return s;
}
void b04_t13_observe(uint32_t va,unsigned width,uint8_t *p)
{
    b04_p2_atomic_add(&t13_bounds,1);
    if (p!=b04_mem_ptr(va,width)) b04_p2_atomic_add(&t13_bad,1);
}

/* Exact integer scan conversion in 48A300. Clip first, then update the
 * left and right values in the same order as 48A4AF..48A4D6. */
typedef struct {
    uint8_t *scratch, *real;
    uint32_t n, a, b, c, d, si, di, bp;
} T13Edge;
static T13Edge t13_ref[B04_LIVE_MAX];
static void t13_store16(uint8_t *p,uint16_t a){memcpy(p,&a,2);}
static void t13_store32(uint8_t *p,uint32_t a){memcpy(p,&a,4);}
static int32_t t13_i16(const uint8_t *p) { int16_t a; memcpy(&a,p,2);return a; }

int b04_t13_edge(uint32_t *bp)
{
    unsigned tid=(unsigned)b04_thread_id;
    if (!(b04_t13_mode&T13_EDGE) || !t13_fast_ok() || tid>=B04_LIVE_MAX ||
        g_eax>65535u || g_ecx<2u || g_esp>UINT32_MAX-0x34u) return 0;
    int32_t end=(int16_t)b04_read16(g_esp+0x30u);
    int32_t clip=(int16_t)b04_read16(g_esp+0x24u);
    int32_t start=(int16_t)g_eax,lo=start>0?start:0,hi=end<clip?end:clip;
    if (end<=start || lo>=hi || hi>576) return 0;
    /* Clipped edges still advance the 16.16 interpolants and the guest
     * counters. Do not translate a pointer outside the visible interval. */
    uint32_t before=(uint32_t)(lo-start),after=(uint32_t)(end-hi);
    uint32_t total=(uint32_t)(end-start),count=(uint32_t)(hi-lo);
    uint32_t bytes=count*20u,va=g_ecx-2u+before*20u;
    if (va>UINT32_MAX-bytes || (va<g_esp+0x34u && g_esp<va+bytes)) return 0;
    uint8_t *base=t08_heap_span(va,bytes,NULL);
    if (!base) return 0;
    T13Edge *ref=&t13_ref[tid];
    uint32_t x=*bp, si=g_esi, di=g_edi, b=g_ebx, d=g_edx;
    const uint32_t dx=b04_read32(g_esp+0x14u),ds=b04_read32(g_esp+0x18u),dt=b04_read32(g_esp+0x28u);
    if (b04_t13_mode&T13_VERIFY) {
        if (ref->scratch) return 0;
        ref->scratch=malloc(bytes);
        if (!ref->scratch) return 0;
        ref->real=base;ref->n=bytes;
        memcpy(ref->scratch,base,bytes);base=ref->scratch;
    }
    x+=before*dx;si+=before*ds;di+=before*dt;
    for (uint32_t i=0;i<count;i++) {
        uint8_t *row=base+i*20u;
        d=(uint32_t)(int16_t)(x>>16);
        if (t13_i16(row)>(int32_t)d) {
            t13_store16(row,(uint16_t)d);t13_store32(row+4,si);t13_store32(row+8,di);
        }
        b=(uint32_t)t13_i16(row+2);
        if ((int32_t)b<(int32_t)d) {
            t13_store16(row+2,(uint16_t)d);t13_store32(row+12,si);t13_store32(row+16,di);
        }
        x+=dx;si+=ds;di+=dt;
    }
    x+=after*dx;si+=after*ds;di+=after*dt;
    if (b04_t13_mode&T13_VERIFY) {
        ref->a=g_eax+total;ref->b=b;ref->c=g_ecx+total*20u;ref->d=d;
        ref->si=si;ref->di=di;ref->bp=x;return 0;
    }
    g_eax+=total;g_ebx=b;g_ecx+=total*20u;g_edx=d;g_esi=si;g_edi=di;*bp=x;
    return 1;
}
void b04_t13_edge_end(uint32_t bp)
{
    unsigned tid=(unsigned)b04_thread_id;
    if (tid>=B04_LIVE_MAX) return;
    T13Edge *r=&t13_ref[tid];
    if (!r->scratch) return;
    b04_p2_atomic_add(&t13_edges,1);
    if (memcmp(r->scratch,r->real,r->n) || r->a!=g_eax || r->b!=g_ebx ||
        r->c!=g_ecx || r->d!=g_edx || r->si!=g_esi || r->di!=g_edi || r->bp!=bp)
        b04_p2_atomic_add(&t13_bad,1);
    free(r->scratch);r->scratch=NULL;
}
void b04_t13_report(void)
{
    if (!b04_t13_mode) return;
    char line[288];
    snprintf(line,sizeof(line),
        "T13 mode=%u stack=%u matrix=%u words=%u edge=%u bad=%u nss=%u fallback=%u nss_bad=%u",
        b04_t13_mode,b04_p2_atomic_add(&t13_stack_n,0),b04_p2_atomic_add(&t13_matrix_n,0),
        b04_p2_atomic_add(&t13_bounds,0),b04_p2_atomic_add(&t13_edges,0),
        b04_p2_atomic_add(&t13_bad,0),b04_p2_atomic_add(&t13_nss_fast,0),
        b04_p2_atomic_add(&t13_nss_decline,0),b04_p2_atomic_add(&t13_nss_diff,0));
    t08_emit(line);
}

/* Approach the terminating byte but leave the final iteration to lifted
 * code. That iteration computes the complete AL/flags/PC postcondition. */
uint32_t b04_t13_to_zero(uint32_t va)
{
    if (!(b04_t13_mode&T13_NSS) || !t13_fast_ok()) return va;
    uint32_t count=b04_guest_read_avail(va);
    if (count>4096u) count=4096u;
    if (!count || va>UINT32_MAX-count) return va;
    const uint8_t *base=b04_mem8_ptr(va);
    const uint8_t *p=memchr(base,0,count);
    if (!p) {
        if (b04_t13_mode&T13_VERIFY) b04_p2_atomic_add(&t13_nss_decline,1);
        return va;
    }
    uint32_t n=(uint32_t)(p-base);
    if (b04_t13_mode&T13_VERIFY) {
        uint32_t i=0;
        while (i<count && b04_read8(va+i)) ++i;
        if (i!=n) b04_p2_atomic_add(&t13_nss_diff,1);
        b04_p2_atomic_add(&t13_nss_fast,1);
        return va;
    }
    return va+n;
}
