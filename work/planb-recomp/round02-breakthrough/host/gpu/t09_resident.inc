/* Per-device residency. No memory is recycled or observed by the guest
 * before a signalled fence. Address equality is only a cache hint; a hit
 * still compares the full source range against the resident bytes. */
atomic_uint b04_t11_mode;
unsigned b04_t14_live, b04_t14_helpers, b04_t14_options, b04_t11_mask, b04_t11_from, b04_t11_until, b04_t11_limit;
static unsigned t11_requested;
static unsigned t14_depth=2u;
typedef struct {
    uintptr_t key;
    uint64_t serial;
    unsigned valid;
} T11Slot;
static struct {
    T11Slot slot[T11_SLOTS];
    uint64_t serial;
    unsigned used, count, target, frame;
    Batch batch;
    uint8_t *expected;
} t11q;

static unsigned t11_request(void)
{
    FILE *fp=fopen("sdmc:/muramasa/b04-t11.txt","rb");
    if (!fp) return 0;
    char mode[16]={0};
    unsigned mask=63, from=0, until=50000, limit=64;
    unsigned workers=1, options=0;
    int n=fscanf(fp,"%15s %u %u %u %u %u %u",mode,&mask,&from,&until,&limit,&workers,&options);
    char trailing;
    bool extra=fscanf(fp," %c",&trailing)==1;
    fclose(fp);
    /* Production CPU bands have no diagnostic frame or draw budget.
     * A malformed live request can never enable a GPU commit mode. */
    if (!strcmp(mode,"bands_live")) {
        if (n!=4 || extra || !mask || mask>31u || from>2u || until>262143u) return 0;
        b04_t14_live=1u;
        t11_requested=T11_BANDS;
        b04_t14_helpers=from;
        b04_t14_options=until;
        b04_t11_mask=mask;
        b04_t11_from=0;
        b04_t11_until=UINT32_MAX;
        b04_t11_limit=0;
        return t11_requested;
    }
    if (n<1 || !mask || mask>63 || until<from || !limit || limit>500000u) return 0;
    if (!strcmp(mode,"verify")) t11_requested=T11_VERIFY;
    else if (!strcmp(mode,"apply")) t11_requested=T11_APPLY;
    else if (!strcmp(mode,"queue")) t11_requested=T11_QUEUE;
    else if (!strcmp(mode,"queue6") && n==5 && !extra) {
        /* Strictly shadow-only. Use the entire T09 pool. */
        t11_requested=T11_QUEUE;
        t14_depth=T11_SLOTS;
    }
    else if ((!strcmp(mode,"bands") || !strcmp(mode,"bands_check")) && workers<=2 && n>=6 && options<=262143u) {
        t11_requested=!strcmp(mode,"bands") ? T11_BANDS : T11_BANDS_VERIFY;
        b04_t14_helpers=workers;
        b04_t14_options=options;
    }
    else return 0;
    b04_t11_mask=mask; b04_t11_from=from; b04_t11_until=until; b04_t11_limit=limit;
    return t11_requested;
}

static int t11_open(void)
{
    Replay *r=&g.replay;
    if (!r->q || !r->cb || !r->mem[1] || !r->shader ||
        dkMemBlockGetSize(r->mem[1]) < (uint32_t)T11_WORDS*4u) return 0;
    for (unsigned i=0;i<4;i++)
        if (!r->mem[i] || !dkMemBlockGetCpuAddr(r->mem[i])) return 0;
    memset(dkMemBlockGetCpuAddr(r->mem[1]),0,T11_WORDS*4u);
    if (dkMemBlockFlushCpuCache(r->mem[1],0,T11_WORDS*4u)!=DkResult_Success) return 0;
    if (t11_requested==T11_QUEUE) {
        t11q.expected=malloc(GW*GH*4u);
        if (!t11q.expected) return 0;
    }
    b04_t11_mode=t11_requested;
    char s[160];
    snprintf(s,sizeof(s),"T11_ON mode=%u mask=%u from=%u until=%u limit=%u pool=%u",
        b04_t11_mode,b04_t11_mask,b04_t11_from,b04_t11_until,b04_t11_limit,T11_WORDS*4u);
    b04_sw_evidence(s);
    return 1;
}

void b04_t11_cancel(void)
{
    t11q.used=t11q.count=t11q.target=t11q.frame=0;
}

void b04_t11_expect(const void *canvas)
{
    if (t11q.expected && t11q.count && canvas) memcpy(t11q.expected,canvas,GW*GH*4u);
}

static unsigned t11_reserve(uintptr_t key)
{
    unsigned best=T11_SLOTS;
    for (unsigned i=0;i<T11_SLOTS;i++) {
        if (t11q.used & (1u<<i)) continue;
        if (key && t11q.slot[i].key==key) return i;
        if (best==T11_SLOTS || t11q.slot[i].serial<t11q.slot[best].serial) best=i;
    }
    return best;
}

/* CPU-cached pages are immutable to the GPU until a successful flush.
 * All submitted GPU work in this queue is fenced before the next call. */
static int t11_stage(const T11Draw *d,T11Cost *cost)
{
    Replay *r=&g.replay;
    uintptr_t key=0;
    for (unsigned y=0;y<GH;y++) if (d->rows[y].a) { key=(uintptr_t)d->rows[y].a; break; }
    unsigned slot=t11_reserve(key);
    if (slot>=T11_SLOTS || t11q.count>=T11_SLOTS || !d->touched) return 0;
    T11Slot *v=&t11q.slot[slot];
    unsigned start=slot*T11_SLOT;
    uint32_t *pool=dkMemBlockGetCpuAddr(r->mem[1]);
    uint32_t low=T11_WORDS, high=0;
    GpuRow *out=t11q.batch.row[t11q.count];
    for (unsigned y=0;y<GH;++y) {
        const T11Row *p=&d->rows[y];
        GpuRow row=p->cmd;
        out[y]=row;
        if (!row.mode) continue;
        unsigned op=row.mode&255u;
        if (!row.count || row.x>=GW || row.count>GW-row.x) return 0;
        if (op==ADD_SOLID || op==ZERO32) continue;
        if (!p->a || !p->n || p->n>T11_STRIDE || op>T11_BILERP_PAIR) return 0;
        if ((op==T11_BILERP || op==T11_BILERP_PAIR) != (p->b!=NULL)) return 0;
        int64_t end=(int64_t)row.phase+(int64_t)(int32_t)row.step*(row.count-1u);
        if (end<0 || end>UINT32_MAX) return 0;
        uint32_t last=((uint32_t)end>row.phase?(uint32_t)end:row.phase)>>16;
        if (last+(p->b?1u:0u)>=p->n) return 0;
        for (unsigned plane=0;plane<(p->b?2u:1u);plane++) {
            const uint8_t *src=plane?p->b:p->a;
            uint32_t at=start+plane*T11_PLANE+y*T11_STRIDE;
            if (plane) out[y].aux=at; else out[y].base=at;
            uint32_t bytes=4*p->n;
            if (v->valid && !memcmp(pool+at,src,bytes)) {cost->reused_bytes+=bytes;continue;}
            memcpy(pool+at,src,bytes);
            cost->upload_bytes+=bytes;
            if (at<low) low=at;
            if (at+p->n>high) high=at+p->n;
        }
    }
    if (high && dkMemBlockFlushCpuCache(r->mem[1],low*4u,(high-low)*4u)!=DkResult_Success)
        return 0;
    v->valid=1; v->key=key; v->serial=++t11q.serial;
    t11q.used|=1u<<slot;
    t11q.count++;
    return 1;
}

/* The queue can replay multiple already executed CPU draws for comparison.
 * APPLY has a hard barrier at each guest call: no live Guest pointer or
 * deferred CPU write can cross the return. */
static int t11_execute(uint32_t *dst,T11Cost *cost)
{
    Replay *r=&g.replay;
    Batch *b=&t11q.batch;
    b->layers=t11q.count;
    uint32_t sizes[]={16u+GH*b->layers*sizeof(GpuRow),T11_WORDS*4u,GW*GH*4u,GW*GH*4u};
    memcpy(dkMemBlockGetCpuAddr(r->mem[0]),b,sizes[0]);
    if (dkMemBlockFlushCpuCache(r->mem[0],0,sizes[0])!=DkResult_Success) return 0;
    DkCmdBuf cb=r->cb;
    dkCmdBufClear(cb);
    const DkShader *program[]={r->shader};
    dkCmdBufBindShaders(cb,DkStageFlag_Compute,program,1);
    for(unsigned i=0;i<4;++i)
        dkCmdBufBindStorageBuffer(cb,DkStage_Compute,i,dkMemBlockGetGpuAddr(r->mem[i]),sizes[i]);
    dkCmdBufDispatchCompute(cb,(GW+15u)/16u,(GH+7u)/8u,1);
    uint64_t t=armGetSystemTick();
    r->in_flight=true;
    dkQueueSubmitCommands(r->q,dkCmdBufFinishList(cb));
    dkQueueSignalFence(r->q,&r->fence,true);
    dkQueueFlush(r->q);
    if (dkFenceWait(&r->fence,500000000LL)!=DkResult_Success || dkQueueIsInErrorState(r->q))
        return 0; /* quarantine until process exit */
    r->in_flight=false;
    cost->wait_ticks=armGetSystemTick()-t;
    t=armGetSystemTick();
    memcpy(dst,dkMemBlockGetCpuAddr(r->mem[3]),sizes[3]);
    cost->read_ticks=armGetSystemTick()-t;
    cost->layers=b->layers;
    return 1;
}

bool b04_t11_submit(const T11Draw *d,uint32_t *dst,T11Cost *cost)
{
    Replay *r=&g.replay;
    if (!b04_t11_mode || !d || !d->canvas || !dst || !cost ||
        r->in_flight || !r->q || dkQueueIsInErrorState(r->q)) return false;
    uint64_t t=armGetSystemTick();
    if (t11q.count && (b04_t11_mode!=T11_QUEUE || t11q.target!=d->va ||
        t11q.frame!=d->frame || !t11q.expected || t11q.count>=T11_SLOTS ||
        memcmp(t11q.expected,d->canvas,GW*GH*4u))) b04_t11_cancel();
    if (!t11q.count) {
        t11q.target=d->va; t11q.frame=d->frame;
        memcpy(dkMemBlockGetCpuAddr(r->mem[2]),d->canvas,GW*GH*4u);
        if (dkMemBlockFlushCpuCache(r->mem[2],0,GW*GH*4u)!=DkResult_Success) goto fail;
    }
    if (!t11_stage(d,cost)) goto fail;
    cost->upload_ticks=armGetSystemTick()-t;
    cost->staged=t11q.count;
    cost->depth=b04_t11_mode==T11_QUEUE?t14_depth:1u;
    if (b04_t11_mode==T11_QUEUE && t11q.count<t14_depth) return true;
    if (!t11_execute(dst,cost)) goto fail;
    b04_t11_cancel();
    return true;
fail:
    b04_t11_cancel();
    b04_sw_evidence("T11_GPU_ERROR fallback=cpu");
    b04_t11_mode=0;
    return false;
}
