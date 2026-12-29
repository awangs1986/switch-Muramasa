/* Instrumented builds only. CPU remains authoritative in every case.
 * Track possible accesses from the *return* of the native 41619B draw to
 * the next dispatch entry, or to a producer/consumer barrier. An address
 * resolution is evidence of a possible read OR write. It is not a proof
 * of a load. Calls using an earlier escaped pointer can bypass this census.
 *
 * tid 2 owns the intervals and the ordinary counters. Other threads only
 * acquire an immutable record number and update atomic flags. Records are
 * never recycled. A closing race is recorded conservatively as a limitation.
 * No pixels, text, game paths, heap addresses or host pointers are logged. */
enum { T14_MEM_CAP=8192, T14_CANVAS_BYTES=1024*576*4 };
enum { T14_NEXT=0,T14_OTHER=1,T14_LAST=2,T14_UNKNOWN=3 };
typedef struct {
    uintptr_t ptr;
    uint32_t canvas,owner,size,kind,site,epoch;
    volatile uint32_t flags;
} T14Touch;
typedef struct {
    unsigned n,possible,foreign,alias,publish,bitblt,callback,nearby,free_req;
    unsigned resolver,span,known,outer,dynamic,exit_callback;
    unsigned a2a2,a2d2,d2a2;
} T14TouchSummary;
static T14Touch t14_slots[T14_MEM_CAP];
static T14TouchSummary t14_seg[4];
static volatile uint32_t t14_live_access,t14_late_access;
static struct {
    unsigned n,enabled,depth,ready,target,kind,site,prev,outer;
    unsigned probes,positive,reported,unmapped,nested,seen,test,epoch;
} t14_guard;

static uint32_t t14_access_id(void)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedCompareExchange((volatile LONG*)&t14_live_access,0,0);
#else
    return __atomic_load_n(&t14_live_access,__ATOMIC_ACQUIRE);
#endif
}
static uint32_t t14_access_set(uint32_t v)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedExchange((volatile LONG*)&t14_live_access,(LONG)v);
#else
    return __atomic_exchange_n(&t14_live_access,v,__ATOMIC_ACQ_REL);
#endif
}
static uint32_t t14_access_flags(volatile uint32_t *p,uint32_t v)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedOr((volatile LONG*)p,(LONG)v);
#else
    return __atomic_fetch_or(p,v,__ATOMIC_RELAXED);
#endif
}
static int t14_conflict(uintptr_t a,size_t n,uintptr_t b,size_t m)
{
    return n && m && (a<=b?b-a<n:a-b<m);
}
void b04_t14_touch(uint32_t va,size_t n,const void *host,uint32_t via)
{
    uint32_t id=t14_access_id();
    if (!id || id>T14_MEM_CAP || !n) return;
    T14Touch *s=&t14_slots[id-1u];
    unsigned exact=t14_conflict(va,n,s->canvas,T14_CANVAS_BYTES);
    unsigned physical=host && t14_conflict((uintptr_t)host,n,s->ptr,T14_CANVAS_BYTES);
    if (b04_thread_id==2 && t14_guard.test) {
        t14_guard.positive+=!!(exact && physical);
        return;
    }
    unsigned mask;
    if (exact || physical) {
        mask=via | (exact!=physical && host?T14_ESCAPE:0u);
        if (b04_thread_id!=2) mask|=T14_FOREIGN;
    } else if (t14_conflict(va,n,s->owner,s->size)) mask=T14_RANGE;
    else return;
    (void)t14_access_flags(&s->flags,mask);
    if (t14_access_id()!=id) b04_p2_atomic_add(&t14_late_access,1u);
}

static void t14_touch_init(void)
{
    char mode[12]={0};
#ifdef __SWITCH__
    FILE *f=fopen("sdmc:/muramasa/b04-t14-touch.txt","rb");
    if (f) {
        if (!fgets(mode,sizeof(mode),f)) mode[0]=0;
        mode[strcspn(mode,"\r\n")]=0;
        fclose(f);
    }
#else
    const char *env=getenv("B04_T14_TOUCH");
    if (env && strlen(env)<sizeof(mode)) memcpy(mode,env,strlen(env)+1u);
#endif
    t14_guard.enabled=!strcmp(mode,"audit");
    t08_emit(t14_guard.enabled?"T14_WATCH enabled=1 cpu_reference=1 coverage=partial":
                                  "T14_WATCH enabled=0 cpu_reference=1 coverage=none");
}

static void t14_touch_account(unsigned id,unsigned cls,unsigned next)
{
    if (!id || id>T14_MEM_CAP) return;
    T14Touch *s=t14_slots+id-1;
    T14TouchSummary *a=t14_seg+cls;
    unsigned f=t14_access_flags(&s->flags,0);
    ++a->n;
    if (f&~(T14_RANGE|T14_CALLBACK|T14_EXIT_CALL)) ++a->possible;
    if (f&T14_FOREIGN) ++a->foreign;
    if (f&T14_ESCAPE) ++a->alias;
    if (f&T14_PUBLISH) ++a->publish;
    if (f&T14_BLIT) ++a->bitblt;
    if (f&T14_CALLBACK) ++a->callback;
    if (f&T14_EXIT_CALL) ++a->exit_callback;
    if (f&T14_RANGE) ++a->nearby;
    if (f&T14_FREE) ++a->free_req;
    if (f&T14_DIRECT) ++a->resolver;
    if (f&T14_SPAN) ++a->span;
    if (f&T14_KNOWN) ++a->known;
    if (s->site==0x4568adu) ++a->outer;
    if (s->site!=0x4568adu && s->site!=0x454ca0u && s->site!=0x454cddu && s->site!=0x454d15u) ++a->dynamic;
    if (cls==T14_NEXT) {
        if (s->kind==1u && next==1u) ++a->a2a2;
        if (s->kind==1u && next==4u) ++a->a2d2;
        if (s->kind==4u && next==1u) ++a->d2a2;
    }
}
static void t14_touch_report(void)
{
    char msg[420];
    for (unsigned i=0;i<4u;++i) {
        const T14TouchSummary *a=t14_seg+i;
        snprintf(msg,sizeof(msg),"T14_ACCESS class=%u count=%u possible=%u resolver=%u span=%u known=%u "
                 "foreign=%u alias=%u publish=%u bitblt=%u call=%u nearby=%u free_req=%u "
                 "scene=%u dynamic=%u a2a2=%u a2d2=%u d2a2=%u exit_call=%u",
                 i,a->n,a->possible,a->resolver,a->span,a->known,a->foreign,a->alias,a->publish,
                 a->bitblt,a->callback,a->nearby,a->free_req,a->outer,a->dynamic,a->a2a2,a->a2d2,a->d2a2,a->exit_callback);
        t08_emit(msg);
    }
    snprintf(msg,sizeof(msg),"T14_WATCH_END armed=%u probes=%u positive=%u lost_race=%u unmapped=%u "
             "nested=%u dispatch=%u cap=%u unproved=1 elided=0",
             t14_guard.n,t14_guard.probes,t14_guard.positive,b04_p2_atomic_add(&t14_late_access,0),
             t14_guard.unmapped,t14_guard.nested,t14_guard.seen,T14_MEM_CAP);
    t08_emit(msg);
    t14_guard.reported=1;
}
static void t14_touch_boundary(void)
{
    if (!t14_guard.enabled || b04_thread_id!=2 || t14_guard.reported) return;
    t14_touch_account(t14_access_set(0),T14_LAST,6u);
    if (!t14_guard.depth && (b04_diag_gate_sets>27u || t14_guard.n==T14_MEM_CAP) && t14_guard.n)
        t14_touch_report();
}
static void t14_touch_before(uint32_t site)
{
    if (!t14_guard.enabled || b04_thread_id!=2 || t14_guard.reported) return;
    if (site!=0x41619bu) {
        if (site==0x4161a9u || site==0x44b6b3u || site==0x454ca0u || site==0x454cddu ||
            site==0x454d15u || site==0x4568adu) {
            unsigned id=t14_access_id();
            if (id) (void)t14_access_flags(&t14_slots[id-1u].flags,T14_CALLBACK|(site==0x4161a9u?T14_EXIT_CALL:0u));
        }
        return;
    }
    if (t14_guard.depth++) {++t14_guard.nested;t14_guard.ready=0;return;}
    t14_guard.prev=t14_access_set(0);
    t14_guard.ready=0;
    t14_guard.site=t14_guard.outer;
    if (b04_diag_gate_sets>=19u && b04_diag_gate_sets<=27u) ++t14_guard.seen;
}
static void t14_touch_draw(uint32_t base,unsigned kind)
{
    if (b04_thread_id!=2 || t14_guard.depth!=1u) return;
    t14_guard.ready=1;
    t14_guard.kind=kind;
    t14_guard.target=base;
}
static void t14_touch_after(uint32_t site)
{
    if (!t14_guard.enabled || b04_thread_id!=2 || t14_guard.reported ||
        site!=0x41619bu || !t14_guard.depth || --t14_guard.depth) return;
    unsigned before=t14_guard.prev,va=t14_guard.target;
    unsigned gate=b04_diag_gate_sets;
    if (!before && (gate<19u || gate>27u)) return;
    GuestHeapAlloc *owner=NULL;
    if (t14_guard.ready && !g_pc && va && va<=UINT32_MAX-T14_CANVAS_BYTES)
        owner=find_alloc_by_guest(va,T14_CANVAS_BYTES);
    if (!owner || !owner->active || !owner->native_ptr ||
        owner->guest_size<T14_CANVAS_BYTES || va-owner->guest_va>owner->guest_size-T14_CANVAS_BYTES) {
        if (gate>=19u && gate<=27u) ++t14_guard.unmapped;
        t14_touch_account(before,T14_UNKNOWN,6u);
        return;
    }
    uintptr_t ptr=(uintptr_t)owner->native_ptr+(va-owner->guest_va);
    if (before) {
        const T14Touch *prev=&t14_slots[before-1u];
        int same=prev->canvas==va && prev->ptr==ptr && prev->owner==owner->guest_va;
        t14_touch_account(before,prev->epoch!=t14_guard.epoch?T14_LAST:
                          same?T14_NEXT:T14_OTHER,t14_guard.kind);
    }
    if (gate<19u || gate>27u || t14_guard.n>=T14_MEM_CAP) return;
    T14Touch *w=t14_slots+t14_guard.n++;
    w->canvas=va; w->ptr=ptr; w->owner=owner->guest_va; w->size=owner->guest_size;
    w->kind=t14_guard.kind; w->site=t14_guard.site; w->epoch=t14_guard.epoch;
    (void)t14_access_set(t14_guard.n);
    if (t14_guard.probes<64u) {
        /* Synthetic lookup only. Excluded from real use counters. */
        ++t14_guard.probes;
        t14_guard.test=1;
        const uint8_t *p=b04_mem8_ptr(va);
        (void)p;
        t14_guard.test=0;
    }
}
