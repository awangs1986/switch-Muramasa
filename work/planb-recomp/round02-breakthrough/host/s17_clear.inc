#if defined(__SWITCH__) && defined(B04_GPU)
extern bool b04_t15_overwrite_zero(uint32_t,uint32_t,uint8_t*,bool);
static unsigned s17_mode;
static volatile uint32_t s17_attempt,s17_span,s17_candidates,s17_taken,s17_test,s17_bad;
static volatile uint64_t s17_zero_us,s17_avoided;

static uint8_t *s17_clear_span(uint32_t dst,uint32_t bytes)
{
    if(!s17_mode || b04_mem_bookkeeping || b04_pc_diag_active || t15_in_blit_capture ||
       watch_active || startupinfo_watch_active || obj_watch_on || b04_slot_on ||
       atomic_load_explicit(&b04_t15_mode,memory_order_acquire)!=T15_RESIDENT)return NULL;
    uint32_t va=atomic_load_explicit(&b04_t15_dirty_va,memory_order_acquire);
    if(!va)return NULL;
    b04_p2_atomic_add(&s17_attempt,1);
    if(!dst || bytes<T15_CANVAS_BYTES || dst>UINT32_MAX-bytes ||
       va<dst || va-dst>bytes-T15_CANVAS_BYTES)return NULL;
    b04_p2_atomic_add(&s17_span,1);
    GuestHeapAlloc *a=find_alloc_by_guest(dst,bytes);
    if(!a || !a->used || !a->active || !a->native_ptr || a->t15_immutable_img ||
       bytes>a->guest_size || dst<a->guest_va || dst-a->guest_va>a->guest_size-bytes ||
       b04_blit_avail(dst)<bytes)return NULL;
    return (uint8_t*)a->native_ptr+(dst-a->guest_va);
}

static void s17_finish(void)
{
    if(!s17_mode)return;
    char line[224];
#define S17_N(k) ((unsigned)b04_t26_ld32(&s17_##k))
    snprintf(line,sizeof line,
        "S17_CLEAR mode=%u attempts=%u covered=%u accepted=%u taken=%u checked=%u bad=%u clear_us=%llu omitted_bytes=%llu",
        s17_mode,S17_N(attempt),S17_N(span),S17_N(candidates),S17_N(taken),S17_N(test),S17_N(bad),
        (unsigned long long)t08_add(&s17_zero_us,0),(unsigned long long)t08_add(&s17_avoided,0));
#undef S17_N
    b04_sw_evidence(line);
}
#else
#define s17_finish() ((void)0)
#endif
