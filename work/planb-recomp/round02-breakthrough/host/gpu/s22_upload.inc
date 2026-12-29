/* A new, nonresident input can be initialized by the existing ZERO32
 * operation iff every BGRA byte is currently zero. No flags from a past
 * write are trusted. Never omit initialization of a nonzero canvas. */
#ifdef __SWITCH__
#include <arm_neon.h>
#endif
static unsigned s22_mode;
static struct {
    atomic_uint attempted,zero,verified,bad,skipped;
    atomic_uint_fast64_t scan_ticks;
} s22;

static void s22_init(void)
{
#ifdef __SWITCH__
    char line[24]={0};
    FILE *f=fopen("sdmc:/muramasa/b04-s22.txt","rb");
    if(f){
        if(fgets(line,sizeof line,f))line[strcspn(line,"\r\n")]=0;
        fclose(f);
    }
    s22_mode=!strcmp(line,"native")?1u:!strcmp(line,"verify")?2u:0u;
#endif
}

static bool s22_all_zero(const uint8_t *p,unsigned bytes)
{
#ifdef __SWITCH__
    while(bytes>=256u){
        uint8x16_t a=vdupq_n_u8(0),b=a,c=a,d=a;
        for(unsigned j=0;j<256u;j+=64u){
            a=vorrq_u8(a,vld1q_u8(p+j));
            b=vorrq_u8(b,vld1q_u8(p+j+16u));
            c=vorrq_u8(c,vld1q_u8(p+j+32u));
            d=vorrq_u8(d,vld1q_u8(p+j+48u));
        }
        if(vmaxvq_u8(vorrq_u8(vorrq_u8(a,b),vorrq_u8(c,d))))return false;
        p+=256u;bytes-=256u;
    }
#endif
    for(unsigned j=0;j<bytes;j++)if(p[j])return false;
    return true;
}

static void s22_zero_layer(void)
{
    GpuRow *out=t15.batch.row[0];
    for(unsigned y=0;y<GH;y++){
        out[y].mode=ZERO32;
        out[y].x=0u;
        out[y].count=GW;
        out[y].factor=0u;
        out[y].base=out[y].phase=out[y].step=out[y].aux=0u;
    }
    t15.batch.layers=1u;
}

void b04_s22_finish(void)
{
    if(!s22_mode)return;
    char msg[202];
    snprintf(msg,sizeof msg,
             "S22_ZERO mode=%u tested=%u allzero=%u checked=%u bad=%u skipped=%u scan_us=%llu",
             s22_mode,atomic_load(&s22.attempted),atomic_load(&s22.zero),
             atomic_load(&s22.verified),atomic_load(&s22.bad),atomic_load(&s22.skipped),
             (unsigned long long)(atomic_load(&s22.scan_ticks)*10u/192u));
    b04_sw_evidence(msg);
}
