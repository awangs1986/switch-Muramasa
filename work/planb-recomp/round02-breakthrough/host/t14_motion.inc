/* Native integer-only spans inside 430DE0. Keep every trigonometric,
 * x87 conversion and clock operation. The lifted final group establishes
 * the original register values and flags. There are no nested guest
 * calls between start and end, so a per-worker shadow loan is sufficient.
 */
unsigned b04_t14_motion;
static volatile uint32_t motion_rows[2],motion_check[2],motion_bad,motion_decline;
typedef struct {
    uint8_t *real;
    uint32_t n,kind,final_a,final_c;
    int32_t min_x,max_x;
    uint8_t shadow[576u*20u];
} T14Motion;
static T14Motion *motion_ref;

void b04_t14_motion_init(void)
{
    char mode[16]={0};
#ifdef __SWITCH__
    FILE *f=fopen("sdmc:/muramasa/b04-t14-motion.txt","rb");
    if (f) {
        if (!fgets(mode,sizeof(mode),f)) mode[0]=0;
        mode[strcspn(mode,"\r\n")]=0;
        fclose(f);
    }
#else
    const char *v=getenv("B04_T14_MOTION");
    if (v && strlen(v)<sizeof(mode)) memcpy(mode,v,strlen(v)+1);
#endif
    if (!strcmp(mode,"native")) b04_t14_motion=T14_ADD_NATIVE;
    if (!strcmp(mode,"verify")) {
        motion_ref=calloc(B04_LIVE_MAX,sizeof(*motion_ref));
        if (motion_ref) b04_t14_motion=T14_ADD_VERIFY;
    }
}
static int t14_overlap(uint32_t a,uint32_t na,uint32_t b,uint32_t nb)
{
    return a<b ? b-a<na : a-b<nb;
}
static int t14_motion_do(unsigned tid,unsigned kind)
{
    if (!t13_fast_ok() || g_eax || tid>=B04_LIVE_MAX ||
        g_edi>UINT32_MAX-0x1204u || g_esp>UINT32_MAX-0x20u) return 0;
    uint8_t *obj=t08_heap_span(g_edi,0x1204u,NULL);
    if (!obj) return 0;
    uint32_t desc=t08_word(obj+0x1200u);
    uint8_t *data=t08_heap_span(desc,0x2cu,NULL);
    if (!data) return 0;
    uint32_t address,n,bytes,delta;
    uint8_t *shift=NULL;
    const int check=b04_t14_motion==T14_ADD_VERIFY;
    if (kind==0) {
        /* 430F50: increment each phase counter, preserving modulo 2^32. */
        if (g_ecx!=t08_word(data+0x28u)) return 0;
        uint8_t *info=t08_heap_span(g_ecx,16u,NULL);
        if (!info) return 0;
        n=t08_word(info+12u);
        if (n<2u || n>2048u) return 0;
        uint32_t base=b04_read32(g_esp+0x1cu);
        uint8_t *state=t08_heap_span(base,0x30u,NULL);
        if (!state) return 0;
        address=t08_word(state+0x2cu); bytes=n*4u; delta=1u;
        if (t14_overlap(address,bytes,base+0x2cu,4u) ||
            t14_overlap(address,bytes,g_ecx+12u,4u) ||
            t14_overlap(address,bytes,g_esp+0x1cu,4u)) return 0;
    } else {
        /* 430F90: four signed 16-bit edges per unrolled guest iteration. */
        uint32_t table=t08_word(data+0x24u);
        if (g_ecx<2u || table>UINT32_MAX-0x2df4u) return 0;
        address=table+0xf4u; n=576u; bytes=n*20u; delta=4u;
        shift=t08_heap_span(g_ecx-2u,n*2u,NULL);
        if (!shift || t14_overlap(address,bytes,g_ecx-2u,n*2u)) return 0;
    }
    uint8_t *dst=t08_heap_span(address,bytes,NULL);
    if (!dst || t14_overlap(address,bytes,g_edi+0x1200u,4u) ||
        t14_overlap(address,bytes,desc+0x24u,8u)) return 0;
    T14Motion *ref=NULL;
    if (check) {
        ref=&motion_ref[tid];
        if (ref->n) return 0;
        ref->kind=kind;
        ref->real=dst;
        ref->n=bytes;
        ref->final_a=kind?n*20u:n;
        ref->final_c=kind?g_ecx+n*2u:g_ecx;
        memcpy(ref->shadow,dst,bytes);
        dst=ref->shadow;
    }
    unsigned count=n-(check?0u:delta);
    if (!kind) {
        for (unsigned i=0;i<count;i++) {
            uint8_t *word=dst+4u*i;
            t13_store32(word,t08_word(word)+1u);
        }
        if (!check) g_eax=count;
    } else {
        int32_t lo=(int32_t)b04_read32(0x5dcaf4u);
        int32_t hi=(int32_t)b04_read32(0x5dcafcu);
        for (unsigned i=0;i<count;i++) {
            uint8_t *edge=dst+20u*i;
            int32_t dx=t13_i16(shift+i*2u);
            int32_t left=(int16_t)(t13_i16(edge)+dx);
            int32_t right=(int16_t)(t13_i16(edge+2)+dx);
            t13_store16(edge,(uint16_t)left);
            t13_store16(edge+2,(uint16_t)right);
            if (lo>left && left>=0) {
                lo=left;
                if (!check) b04_write32(0x5dcaf4u,(uint32_t)lo);
            }
            if (hi<right && right<=1024) {
                hi=right;
                if (!check) b04_write32(0x5dcafcu,(uint32_t)hi);
            }
        }
        if (check) {ref->min_x=lo;ref->max_x=hi;}
        else {g_eax=count*20u;g_ecx+=count*2u;}
    }
    b04_p2_atomic_add(&motion_rows[kind],count);
    return 1;
}
void b04_t14_motion_start(unsigned kind)
{
    if (!t14_motion_do((unsigned)b04_thread_id,kind)) b04_p2_atomic_add(&motion_decline,1);
}
void b04_t14_motion_end(unsigned kind)
{
    unsigned tid=(unsigned)b04_thread_id;
    if (!motion_ref || tid>=B04_LIVE_MAX) return;
    T14Motion *ref=&motion_ref[tid];
    if (!ref->n || ref->kind!=kind) return;
    if (memcmp(ref->real,ref->shadow,ref->n) || ref->final_a!=g_eax ||
        ref->final_c!=g_ecx || (kind && ((uint32_t)ref->min_x!=b04_read32(0x5dcaf4u) ||
                                       (uint32_t)ref->max_x!=b04_read32(0x5dcafcu))))
        b04_p2_atomic_add(&motion_bad,1);
    b04_p2_atomic_add(&motion_check[kind],1);
    ref->n=0;
}
void b04_t14_motion_report(void)
{
    if (!b04_t14_motion) return;
    char line[240];
    snprintf(line,sizeof(line),"T14_MOTION mode=%u phase_rows=%u shift_rows=%u phase_verify=%u shift_verify=%u fallback=%u bad=%u",
             b04_t14_motion,b04_p2_atomic_add(&motion_rows[0],0),b04_p2_atomic_add(&motion_rows[1],0),
             b04_p2_atomic_add(&motion_check[0],0),b04_p2_atomic_add(&motion_check[1],0),
             b04_p2_atomic_add(&motion_decline,0),b04_p2_atomic_add(&motion_bad,0));
    t08_emit(line);
}
