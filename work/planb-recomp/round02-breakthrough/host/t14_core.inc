/* A single native block loop may borrow a complete live heap span.
 * Do not combine across calls, zero a rounded-up SSE tail, elide the MMX
 * writeback, change the live string or retain a pointer after the leaf.
 * An unrecognised range still goes through every original store. */
static unsigned t14_switch_mode(const char *file,const char *name)
{
    char opt[16]={0};
#ifdef __SWITCH__
    (void)name;
    FILE *f=fopen(file,"rb");
    if (f) {
        if (!fgets(opt,sizeof(opt),f)) opt[0]=0;
        opt[strcspn(opt,"\r\n")]=0;
        fclose(f);
    }
#else
    (void)file;
    const char *env=getenv(name);
    if (env && strlen(env)<sizeof(opt)) memcpy(opt,env,strlen(env)+1u);
#endif
    return !strcmp(opt,"verify")?T14_ADD_VERIFY:!strcmp(opt,"native")?T14_ADD_NATIVE:0u;
}
unsigned b04_t14_idle;

static volatile uint64_t t14_bulk_bytes,t14_bulk_time;
static volatile uint32_t t14_bulk_hits[2],t14_bulk_checks,t14_bulk_bad,t14_bulk_fallback;

static volatile uint32_t t14_idle_hits,t14_idle_checks,t14_idle_bad,t14_idle_miss;
static volatile uint32_t t14_idle_nolock;

static void t14_core_init(void)
{
    b04_t14_stream=t14_switch_mode("sdmc:/muramasa/b04-t14-stream.txt","B04_T14_STREAM");
    b04_t14_text=t14_switch_mode("sdmc:/muramasa/b04-t14-text.txt","B04_T14_TEXT");
    t14_fit_mode=t14_switch_mode("sdmc:/muramasa/b04-t14-fit.txt","B04_T14_FIT");
    t14_bulk_mode=t14_switch_mode("sdmc:/muramasa/b04-t14-bulk.txt","B04_T14_BULK");
    t14_names_mode=t14_switch_mode("sdmc:/muramasa/b04-t14-names.txt","B04_T14_NAMES");
    b04_t14_idle=t14_switch_mode("sdmc:/muramasa/b04-t14-idle.txt","B04_T14_IDLE");
}
static void t14_clear_blocks(uint32_t dst,uint32_t blocks,uint32_t stride)
{
    uint32_t bytes=blocks*stride;
    uint8_t *view=NULL;
    uint64_t start=0;
    if (t14_bulk_mode && blocks && blocks<=UINT32_MAX/stride &&
        dst<=UINT32_MAX-bytes && t13_fast_ok() && !obj_watch_on) {
        view=t08_heap_span(dst,bytes,NULL);
        if (view) {
            b04_p2_atomic_add(&t14_bulk_hits[stride==128u],1u);
            t08_add(&t14_bulk_bytes,bytes);
            start=b04_p2_now_us();
            if (t14_bulk_mode==T14_ADD_NATIVE) {
                memset(view,0,bytes);
                t08_add(&t14_bulk_time,b04_p2_now_us()-start);
                return;
            }
        } else b04_p2_atomic_add(&t14_bulk_fallback,1u);
    }
    /* Keep the reference walker for verify. Check the mapping at every
     * block boundary and compare the actual bytes of the entire span. */
    uint32_t off=0,bad=0;
    do {
        if (view && (b04_mem8_ptr(dst)!=view+off ||
                     b04_mem8_ptr(dst+stride-1u)!=view+off+stride-1u)) bad=1;
        b04_guest_zero_fill(dst,stride);
        dst+=stride;
        off+=stride;
    } while (--blocks!=0u);
    if (view) {
        t08_add(&t14_bulk_time,b04_p2_now_us()-start);
        uint8_t any=0;
        for (uint32_t i=0;i<bytes;++i) any|=view[i];
        if (bad || any || off!=bytes) b04_p2_atomic_add(&t14_bulk_bad,1u);
        b04_p2_atomic_add(&t14_bulk_checks,1u);
    }
}

/* Both initial bytes were read by the existing nonempty path. The
 * equality leaf has no locale transformation. Direct ranges end at the
 * live allocation or the current image, with no cross-command key. */
static int t14_names_compare(uint32_t a,uint32_t b)
{
    if (!t13_fast_ok() || obj_watch_on) return -1;
    uint32_t na=b04_blit_src_avail(a),nb=b04_blit_src_avail(b);
    uint32_t n=na<nb?na:nb;
    if (n>256u) n=256u;
    if (!n || a>UINT32_MAX-n || b>UINT32_MAX-n) return -1;
    const uint8_t *pa=b04_mem8_ptr(a),*pb=b04_mem8_ptr(b);
    if (!pa || !pb) return -1;
    for (uint32_t i=0;i<n;++i) {
        uint8_t c=pa[i];
        if (c!=pb[i]) return 0;
        if (!c) return 1;
    }
    return -1;
}

/* t14_idle_begin/end are inserted around exactly eight fixed slots.
 * The clock before the first call, late method and conditional render all
 * keep their original behaviour. Refuse the entire shortcut on ANY live
 * action, instrumentation that observes memory, or loss of the render
 * mutex. Every accepted method is the same 454BD0 return -1 stub. */
typedef struct {
    uint32_t obj,sp,expected,si,bx,bp;
    uint8_t *words;
} T14IdleCheck;
static T14IdleCheck t14_idle_ref;
static const uint32_t t14_idle_sites[8]={
    0x44b96au,0x44b979u,0x44b98au,0x44b9a2u,0x44b9bau,0x44b9d2u,0x44b9eau,0x44ba17u
};
static int t14_idle_locked(void)
{
    uint32_t lock=b04_read32(0x005d490cu);
    b04_obj_lock();
    const B04GuestHandle *mu=find_guest_handle(lock);
    int owns=mu && mu->kind==B04_HANDLE_MUTEX && mu->mutex_owner==3u && mu->mutex_recursion;
    b04_obj_unlock();
    return owns;
}
int b04_t14_idle_begin(uint32_t bp)
{
    if (b04_thread_id!=2 || bp!=0x4568f0u || !t13_fast_ok() || obj_watch_on ||
        g_pc || (b04_t08_flags&(T08_DISPATCH|T08_ABI))!=(T08_DISPATCH|T08_ABI) ||
        result.platform_call_count<B04_MAX_PLATFORM_CALLS ||
        g_esp<8u || (g_esp&3u) || g_esi>UINT32_MAX-16u || g_edx>UINT32_MAX-0x125cu) return 0;
    uint32_t obj=g_edx,sp=g_esp;
    T08Stack *slot=&t08_stacks[2];
    uint32_t delta=sp-8u-slot->va;
    if (!slot->ptr || slot->size<8u || delta>slot->size-8u ||
        t14_overlap(sp-8u,8u,g_esi+12u,4u) || t14_overlap(sp-8u,8u,obj+0x123cu,32u)) return 0;
    if (!t14_idle_locked()) {b04_p2_atomic_add(&t14_idle_nolock,1u);return 0;}
    const uint8_t *link=t14_heap_known(g_esi+12u,4u);
    const uint8_t *slots=t14_heap_known(obj+0x123cu,32u);
    if (!link || t08_word(link)!=obj || !slots) {
        b04_p2_atomic_add(&t14_idle_miss,1u);
        return 0;
    }
    /* Eight dwords 123C..1258 are used in a different order. The branch
     * after slot 1258 compares that slot with BP=4568F0, so no store can
     * follow a checked 454BD0. No firing method is skipped. */
    for (unsigned i=0;i<8u;++i) {
        if (t08_word(slots+4u*i)!=0x454bd0u || find_binding_by_site(t14_idle_sites[i])) {
            b04_p2_atomic_add(&t14_idle_miss,1u);
            return 0;
        }
    }
    uint8_t *words=slot->ptr+delta;
    b04_p2_atomic_add(&t14_idle_hits,1u);
    if (b04_t14_idle==T14_ADD_VERIFY) {
        T14IdleCheck *p=&t14_idle_ref;
        if (p->words) {b04_p2_atomic_add(&t14_idle_bad,1u);return 0;}
        p->obj=obj; p->sp=sp; p->expected=g_expected_ret; p->si=g_esi;
        p->bx=g_ebx; p->bp=bp; p->words=words;
        return 0;
    }
    /* Mirror every argument/return-address pair, including the final
     * unpopped argument, without entering the general dispatcher. */
    for (unsigned i=0;i<8u;++i) {
        t13_store32(words+4u,obj);
        t13_store32(words,t14_idle_sites[i]+2u);
        b04_liveness_bump();
        ++result.platform_call_total;
        ++result.dispatcher_steps;
    }
    result.boundary_site=result.stop_site=result.stop_pc=0x44ba17u;
    result.target_raw=result.stop_target=0x454bd0u;
    result.saved_esp=sp; result.dispatcher_used=1;
    result.last_success_pc=0x44ba19u;
    result.last_success_what="guest_code_indirect_return";
    result.last_success_aux=0x454bd0u;
    g_eax=UINT32_MAX;g_ecx=g_edx=0x454bd0u;g_edi=0;
    g_esp=sp-4u;
    B04_SET_PC(0x454bd0u);
    return 1;
}

void b04_t14_idle_end(uint32_t bp)
{
    T14IdleCheck *p=&t14_idle_ref;
    if (b04_thread_id!=2 || !p->words) return;
    if (g_pc || g_eax!=UINT32_MAX || g_ecx!=0x454bd0u || g_edx!=0x454bd0u ||
        g_edi || g_esp!=p->sp-4u || g_expected_ret!=p->expected || g_esi!=p->si ||
        g_ebx!=p->bx || bp!=p->bp || g_insn_pc!=0x454bd0u ||
        t08_word(p->words)!=0x44ba19u || t08_word(p->words+4u)!=p->obj)
        b04_p2_atomic_add(&t14_idle_bad,1u);
    p->words=NULL;
    b04_p2_atomic_add(&t14_idle_checks,1u);
}
static void t14_core_report(void)
{
    char line[312];
    t14_text_report();
    t14_stream_report();
    if (t14_fit_mode) {
        snprintf(line,sizeof(line),"T14_FIT mode=%u calls=%u released=%u skipped=%llu slots=%llu "
                 "refused=%u checked=%u bad=%u fast_us=%llu original_us=%llu",
                 t14_fit_mode,b04_p2_atomic_add(&t14_fit_calls,0),b04_p2_atomic_add(&t14_fit_releases,0),
                 (unsigned long long)t08_add(&t14_fit_skipped,0),(unsigned long long)t08_add(&t14_fit_slots,0),
                 b04_p2_atomic_add(&t14_fit_failed,0),b04_p2_atomic_add(&t14_fit_checks,0),
                 b04_p2_atomic_add(&t14_fit_mismatch,0),
                 (unsigned long long)t08_add(&t14_fit_fast_us,0),(unsigned long long)t08_add(&t14_fit_old_us,0));
        t08_emit(line);
    }
    if (t14_bulk_mode) {
        snprintf(line,sizeof(line),"T14_BULK mode=%u mmx=%u sse=%u bytes=%llu us=%llu verify=%u bad=%u fallback=%u",
                 t14_bulk_mode,b04_p2_atomic_add(&t14_bulk_hits[0],0),b04_p2_atomic_add(&t14_bulk_hits[1],0),
                 (unsigned long long)t08_add(&t14_bulk_bytes,0),(unsigned long long)t08_add(&t14_bulk_time,0),
                 b04_p2_atomic_add(&t14_bulk_checks,0),b04_p2_atomic_add(&t14_bulk_bad,0),
                 b04_p2_atomic_add(&t14_bulk_fallback,0));
        t08_emit(line);
    }
    if (t14_names_mode) {
        snprintf(line,sizeof(line),"T14_NAMES mode=%u hit=%u decline=%u checked=%u bad=%u",
                 t14_names_mode,b04_p2_atomic_add(&t14_names_hits,0),b04_p2_atomic_add(&t14_names_short,0),
                 b04_p2_atomic_add(&t14_names_checks,0),b04_p2_atomic_add(&t14_names_bad,0));
        t08_emit(line);
    }
    if (b04_t14_idle) {
        snprintf(line,sizeof(line),"T14_IDLE mode=%u hit=%u miss=%u nolock=%u checked=%u bad=%u",
                 b04_t14_idle,b04_p2_atomic_add(&t14_idle_hits,0),b04_p2_atomic_add(&t14_idle_miss,0),
                 b04_p2_atomic_add(&t14_idle_nolock,0),b04_p2_atomic_add(&t14_idle_checks,0),
                 b04_p2_atomic_add(&t14_idle_bad,0));
        t08_emit(line);
    }
}
