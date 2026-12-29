/* Lookup after the page owners and MRU miss. The existing allocator puts
 * all live and reserved ranges in guest_va order under b04_heap_lock.
 * Search only with that same lock held. Never retain a new pointer on
 * the side or change the old cache invalidation policy. A gap, inactive
 * reservation or range split falls through to the old full scan. */
static unsigned t14_index_mode;
static volatile uint32_t t14_index_hits,t14_index_scan,t14_index_bad;
static volatile uint32_t t14_index_probes,t14_index_fast_us,t14_index_scan_us;

static void t14_index_init(void)
{
    char opt[18]={0};
#ifdef __SWITCH__
    FILE *f=fopen("sdmc:/muramasa/b04-t14-index.txt","rb");
    if (f) {
        if (!fgets(opt,sizeof(opt),f)) opt[0]=0;
        opt[strcspn(opt,"\r\n")]=0;
        fclose(f);
    }
#else
    const char *v=getenv("B04_T14_INDEX");
    if (v && strlen(v)<sizeof(opt)) memcpy(opt,v,strlen(v)+1u);
#endif
    if (!strcmp(opt,"native")) t14_index_mode=1u;
    if (!strcmp(opt,"verify")) t14_index_mode=2u;
}
static GuestHeapAlloc *t14_lookup_locked(uint32_t va,size_t width)
{
    unsigned lo=0,hi=heap_sorted_count;
    if (!width || !hi || hi>B04_MAX_HEAP_ALLOCS) return NULL;
    while (lo<hi) {
        unsigned mid=lo+(hi-lo)/2u;
        if (heap_allocs[heap_sorted[mid]].guest_va<=va) lo=mid+1u;
        else hi=mid;
    }
    if (!lo) return NULL;
    GuestHeapAlloc *a=&heap_allocs[heap_sorted[lo-1u]];
    if (!a->used || !a->active || !a->native_ptr || width>a->guest_size ||
        va-a->guest_va>a->guest_size-width) return NULL;
    /* Prove disjointness from neighbours too, including inactive but
     * already reserved ranges. Ambiguity keeps the original scan order. */
    if (lo>=2u) {
        const GuestHeapAlloc *p=&heap_allocs[heap_sorted[lo-2u]];
        if (p->guest_va>=a->guest_va || p->guest_size>a->guest_va-p->guest_va) return NULL;
    }
    if (lo<heap_sorted_count) {
        const GuestHeapAlloc *n=&heap_allocs[heap_sorted[lo]];
        if (n->guest_va<=a->guest_va || a->guest_size>n->guest_va-a->guest_va) return NULL;
    }
    return a;
}
static GuestHeapAlloc *t14_index_locked(uint32_t va,size_t width)
{
    if (!t14_index_mode) return find_alloc_scan(va,width);
    int check=t14_index_mode==2u;
    uint64_t start=check?b04_p2_now_us():0;
    GuestHeapAlloc *fast=t14_lookup_locked(va,width);
    uint64_t mid=check?b04_p2_now_us():0;
    if (fast) b04_p2_atomic_add(&t14_index_hits,1u);
    if (!check && fast) return fast;
    GuestHeapAlloc *old=find_alloc_scan(va,width);
    if (check) {
        uint64_t end=b04_p2_now_us();
        b04_p2_atomic_add(&t14_index_probes,1u);
        if (fast && fast!=old) b04_p2_atomic_add(&t14_index_bad,1u);
        b04_p2_atomic_add(&t14_index_fast_us,(uint32_t)(mid-start));
        b04_p2_atomic_add(&t14_index_scan_us,(uint32_t)(end-mid));
    }
    if (!fast) b04_p2_atomic_add(&t14_index_scan,1u);
    return old;
}
