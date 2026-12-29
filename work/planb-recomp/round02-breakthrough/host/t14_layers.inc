/* Diagnostic census only. Count a 32-pixel A2 group as an identity only
 * when every scaled BGRA contribution is zero. Alpha is deliberately
 * included. Sample six rows of a 576-line canvas; rotate the first row
 * across calls. Never make a drawing decision from this sample. */
typedef struct {
    uint32_t total,zero,uniform,rows,blank;
} T14Density;
static T14Density t14_density[4];
static unsigned t14_sample_phase;

static void t14_sample_add_row(const B04BlitRow *r,unsigned variant,unsigned pixels)
{
    if (variant>3u || r->S || r->F>255u || pixels<32u || pixels>GW ||
        r->n!=pixels*4u || (variant==3u && (r->pa || (pixels&15u))) ||
        (!r->sbase && !r->src && variant!=3u)) return;
    T14Density *a=t14_density+variant;
    unsigned n=pixels/32u;
    uint32_t phase=r->P,active=0;
    for (unsigned k=0;k<n;++k) {
        uint32_t zero=0u,same=0u,first=0u;
        for (unsigned i=0;i<32u;++i,phase+=r->R) {
            uint32_t c;
            if (variant==3u) c=(i&1u)?r->color2:r->color;
            else {
                const uint8_t *p=r->src?r->src+4u*(k*32u+i):r->sbase+4u*(phase>>16);
                memcpy(&c,p,4u);
            }
            uint32_t w=r->pa?((c>>24)*r->F)>>8:r->F;
            uint32_t pair=((c&0x00ff00ffu)*w>>8)&0x00ff00ffu;
            uint32_t inc=pair|((((c>>8)&0x00ff00ffu)*w)&0xff00ff00u);
            if (!i) first=inc;
            same|=first^inc;
            zero|=inc;
        }
        ++a->total;
        a->zero+=zero==0;
        a->uniform+=same==0;
        active|=zero;
    }
    ++a->rows;
    if (pixels==n*32u && !active) ++a->blank;
}
static void t14_density_report(void)
{
    for (unsigned i=0;i<4u;++i) {
        T14Density *a=t14_density+i;
        if (!a->total) continue;
        char line[160];
        snprintf(line,sizeof(line),"T14_DENSITY src=%u blocks=%u identity=%u uniform=%u rows=%u blank=%u",
                 i,a->total,a->zero,a->uniform,a->rows,a->blank);
        b04_sw_evidence(line);
    }
}

/* Owner-only survey of the dense transition. Count equal adjacent
 * source rows only when the entire sampled span matches, and never
 * retain a guest pointer once the draw returns. Diagnostic mode only. */
enum { T14_LAYER_BINS=6*4 };
typedef struct {
    uint64_t px,repeated,prep,kernel,step;
    uint32_t calls,rows,lo,hi,min_f,max_f;
} T14Layer;
static T14Layer t14_layer[T14_LAYER_BINS];
static unsigned t14_survey_done;
static void t14_layer_report(void)
{
    t14_density_report();
    for (unsigned b=0;b<T14_LAYER_BINS;++b) {
        const T14Layer *l=&t14_layer[b];
        if (!l->calls) continue;
        char line[328];
        snprintf(line,sizeof(line),"T14_LAYER kind=%u src=%u calls=%u rows=%u pixels=%llu "
             "equal=%llu prep_us=%llu kernel_us=%llu min_step=%u max_step=%u mean_step=%llu min_f=%u max_f=%u",
             b/4u,b%4u,l->calls,l->rows,(unsigned long long)l->px,
             (unsigned long long)l->repeated,(unsigned long long)t11_us(l->prep),
             (unsigned long long)t11_us(l->kernel),l->lo,l->hi,
             (unsigned long long)(l->step/l->rows),l->min_f,l->max_f);
        b04_sw_evidence(line);
    }
}
static void t14_layer_sample(const T11Draw *d,uint64_t start,uint64_t finish)
{
    unsigned gate=b04_diag_gate_sets;
    if (t14_survey_done || gate<21u) return;
    if (gate>26u) {
        t14_survey_done=1;
        t14_layer_report();
        return;
    }
    uint32_t key=UINT32_MAX;
    const uint8_t *prev=NULL;
    uint32_t phase=0,step=0,count=0,weight=0,alpha=0;
    unsigned kind=d->kind;
    unsigned phase_y=kind==B04_BLIT_A2 ? t14_sample_phase++%96u:GH;
    for (unsigned y=0;y<GH;++y) {
        const GpuRow *cmd=&d->rows[y].cmd;
        if (!cmd->mode) {prev=NULL;continue;}
        const uint8_t *ptr;
        uint32_t p,s,f,pa,variant;
        if (kind<3u) {
            const B04BlitRow *r=&bands->cf[y];
            p=r->P; s=r->R; f=r->F; pa=r->pa;
            ptr=r->src?r->src:r->sbase;
            variant=r->variant==B04_BV_SOLID?3u:r->src?0u:pa?2u:1u;
            if (y%96u==phase_y)
                t14_sample_add_row(r,variant,cmd->count);
        } else {
            const B04B52Row *r=&bands->b52[y];
            p=r->P; s=r->R; f=r->F;
            pa=r->variant==B04_B52_V_PAGE_A || r->variant==B04_B52_V_LIN_A;
            ptr=r->src?r->src:r->sbase;
            variant=r->src?0u:pa?2u:1u;
        }
        /* Bucket the complete call by its first painted row. */
        if (key==UINT32_MAX) {
            key=kind*4u+variant;
            T14Layer *l=&t14_layer[key];
            if (!l->calls) {l->lo=UINT32_MAX;l->min_f=255u;}
            ++l->calls;
            l->prep+=start-t11.begin_tick;
            l->kernel+=finish-start;
        }
        T14Layer *l=&t14_layer[key];
        l->px+=cmd->count; ++l->rows;
        if (ptr && ptr==prev && p==phase && s==step && count==cmd->count &&
            f==weight && pa==alpha) l->repeated+=count;
        if (s>l->hi) l->hi=s;
        if (s<l->lo) l->lo=s;
        if (f>l->max_f) l->max_f=f;
        if (f<l->min_f) l->min_f=f;
        l->step+=s;
        prev=ptr; phase=p; step=s; count=cmd->count; weight=f; alpha=pa;
    }
}
