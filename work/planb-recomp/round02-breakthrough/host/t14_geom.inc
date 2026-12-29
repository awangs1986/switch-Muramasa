/* 48A2D0 clears 20-byte edge records, 48A222 fills the five adjacent
 * fixed-point arrays. Leave the final iteration and all returns to the
 * lifted body. Verification checks the complete arrays after that body. */
unsigned b04_t14_geom;
static volatile uint32_t geom_rows[2],geom_decline,geom_check,geom_bad;
typedef struct {
    uint8_t *dst;
    uint32_t bytes,kind,last_a,last_c,last_si;
    uint8_t scratch[576u*20u];
} T14GeomRef;
static T14GeomRef *geom_checks;

void b04_t14_geom_init(void)
{
    char mode[16]={0};
#ifdef __SWITCH__
    FILE *f=fopen("sdmc:/muramasa/b04-t14-geom.txt","rb");
    if (f) {
        if (!fgets(mode,sizeof(mode),f)) mode[0]=0;
        mode[strcspn(mode,"\r\n")]=0;
        fclose(f);
    }
#else
    const char *s=getenv("B04_T14_GEOM");
    if (s && strlen(s)<sizeof(mode)) memcpy(mode,s,strlen(s)+1u);
#endif
    if (!strcmp(mode,"native")) b04_t14_geom=T14_ADD_NATIVE;
    else if (!strcmp(mode,"verify")) {
        geom_checks=calloc(B04_LIVE_MAX,sizeof(*geom_checks));
        if (geom_checks) b04_t14_geom=T14_ADD_VERIFY;
    }
}

static uint8_t *t14_geom_begin(unsigned kind,uint8_t *dst,uint32_t n)
{
    if (!dst) return NULL;
    if (b04_t14_geom!=T14_ADD_VERIFY) return dst;
    T14GeomRef *ref=&geom_checks[(unsigned)b04_thread_id];
    if (ref->bytes || !n || n>sizeof(ref->scratch)) return NULL;
    ref->kind=kind;
    ref->bytes=n;
    ref->dst=dst;
    ref->last_a=g_eax+n;
    ref->last_c=g_ecx+576u*4u;
    ref->last_si=g_esi+576u*20u;
    return ref->scratch;
}

void b04_t14_geom_end(unsigned kind)
{
    unsigned tid=(unsigned)b04_thread_id;
    if (tid>=B04_LIVE_MAX || !geom_checks) return;
    T14GeomRef *ref=&geom_checks[tid];
    if (!ref->bytes || kind!=ref->kind) return;
    if (memcmp(ref->dst,ref->scratch,ref->bytes) ||
        (!kind ? (g_eax!=ref->last_a || g_edx!=0u) :
                 (g_esi!=ref->last_si || g_ecx!=ref->last_c)))
        b04_p2_atomic_add(&geom_bad,1);
    b04_p2_atomic_add(&geom_check,1);
    ref->bytes=0;
}

void b04_t14_geom_clear(void)
{
    if (!t13_fast_ok() || (unsigned)b04_thread_id>=B04_LIVE_MAX ||
        g_edx<2u || g_edx>576u || g_ecx || g_eax<16u) goto decline;
    uint32_t bytes=g_edx*20u;
    uint8_t *dst=t14_geom_begin(0,t08_heap_span(g_eax-16u,bytes,NULL),bytes);
    if (!dst) goto decline;
    uint32_t n=g_edx-(b04_t14_geom==T14_ADD_NATIVE);
    memset(dst,0,n*20u);
    for (uint32_t i=0;i<n;i++) t13_store32(dst+i*20u,0x80007fffu);
    if (b04_t14_geom==T14_ADD_NATIVE) {g_eax+=n*20u;g_edx=1;}
    b04_p2_atomic_add(&geom_rows[0],n);
    return;
decline:
    b04_p2_atomic_add(&geom_decline,1);
}

void b04_t14_geom_setup(uint32_t *bp)
{
    if (!t13_fast_ok() || (unsigned)b04_thread_id>=B04_LIVE_MAX ||
        *bp!=576u || g_edx || g_ecx!=g_edi+0x3ff4u || g_esi!=g_edi+0xf4u)
        goto decline;
    uint8_t *table=t08_heap_span(g_edi,0x5af4u,NULL);
    if (!table) goto decline;
    uint8_t *dst=t14_geom_begin(1,table+0x2df4u,5u*576u*4u);
    if (!dst) goto decline;
    uint32_t w=t08_word(table+0x68);
    unsigned n=b04_t14_geom==T14_ADD_VERIFY?576u:575u;
    for (unsigned i=0;i<n;++i) {
        const uint8_t *edge=table+0xf4u+20u*i;
        int width=t13_i16(edge+2)-t13_i16(edge);
        uint32_t p=0,q=0,r=0,s=0,count=0;
        if (width>0) {
            count=(uint32_t)width;
            p=t08_word(edge+4); q=t08_word(edge+8);
            int32_t dx=(int32_t)(t08_word(edge+12)-p);
            int32_t dy=(int32_t)(t08_word(edge+16)-q);
            r=(uint32_t)(dx/width); s=(uint32_t)(dy/width);
            uint32_t units=(uint32_t)(dx>>16);
            if ((count==w || count==w-1u) && (units==w || units==w-1u)) r=0x10000u;
        }
        uint8_t *row=dst+i*4u;
        t13_store32(row,count);
        t13_store32(row+0x900u,p);
        t13_store32(row+0x1200u,q);
        t13_store32(row+0x1b00u,r);
        t13_store32(row+0x2400u,s);
    }
    if (b04_t14_geom==T14_ADD_NATIVE) {
        g_ecx+=n*4u;g_esi+=n*20u;*bp=1u;
    }
    b04_p2_atomic_add(&geom_rows[1],n);
    return;
decline:
    b04_p2_atomic_add(&geom_decline,1);
}

void b04_t14_geom_report(void)
{
    if (!b04_t14_geom) return;
    char line[192];
    snprintf(line,sizeof(line),"T14_GEOM mode=%u clear_rows=%u setup_rows=%u fallback=%u verify=%u bad=%u",
             b04_t14_geom,b04_p2_atomic_add(&geom_rows[0],0),b04_p2_atomic_add(&geom_rows[1],0),
             b04_p2_atomic_add(&geom_decline,0),b04_p2_atomic_add(&geom_check,0),
             b04_p2_atomic_add(&geom_bad,0));
    t08_emit(line);
}
