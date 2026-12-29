/* Monitor snapshots are cumulative and may straddle a completed call.
 * Compare deltas on the same tid, never sum different tids as wall time. */
void b04_t08_report(void)
{
    b04_t13_report();
    b04_t30a_report();
    b04_t14_add_report();
    b04_t14_geom_report();
    b04_t14_motion_report();
    b04_t14_rect_report();
    if (t14_index_mode) {
        char idxline[196];
        snprintf(idxline,sizeof(idxline),"T14_INDEX mode=%u hit=%u miss=%u checks=%u bad=%u index_us=%u scan_us=%u",
            t14_index_mode,b04_p2_atomic_add(&t14_index_hits,0),b04_p2_atomic_add(&t14_index_scan,0),
            b04_p2_atomic_add(&t14_index_probes,0),b04_p2_atomic_add(&t14_index_bad,0),
            b04_p2_atomic_add(&t14_index_fast_us,0),b04_p2_atomic_add(&t14_index_scan_us,0));
        t08_emit(idxline);
    }
    t14_script_report();
    t15_sidx_report();
    b04_t14_record_report();
    t14_core_report();
    t14_v3_report();
    t14_gate_report();
#ifdef __SWITCH__
    t24_wake_report();
#endif
    t14_wait_report();
    t14_host_report();
    if (!(b04_t08_flags & (T08_VERIFY|T08_MEASURE))) return;
    static const char *const names[] = {
#define T08_NAME(id,fn) #id,
        T08_SCOPES(T08_NAME)
#undef T08_NAME
    };
    char line[896];
    if (b04_t08_flags & T08_VERIFY) {
        snprintf(line,sizeof(line),"T08_CHECK vm=%u vm_bad=%u dispatch=%u dispatch_bad=%u table_walks=%u dst_checks=%u row_bad=%u",
                 b04_p2_atomic_add(&t08_vm_checked,0), b04_p2_atomic_add(&t08_vm_bad,0),
                 b04_p2_atomic_add(&t08_dispatch_checks,0), b04_p2_atomic_add(&t08_dispatch_bad,0),
                 b04_p2_atomic_add(&t08_table_walks,0),b04_p2_atomic_add(&t08_dst_checks,0),
                 b04_p2_atomic_add(&t08_table_bad,0));
        t08_emit(line);
        snprintf(line,sizeof(line),"T08_ABI push=%u pop=%u ret=%u stack_bad=%u empty=%u",
                 b04_p2_atomic_add(&t08_stack_checks[0],0),b04_p2_atomic_add(&t08_stack_checks[1],0),
                 b04_p2_atomic_add(&t08_stack_checks[2],0),b04_p2_atomic_add(&t08_stack_bad,0),
                 b04_p2_atomic_add(&t08_empty_checks,0));
        t08_emit(line);
    }
    if (!(b04_t08_flags & T08_MEASURE)) return;
    t14_slow_report();
    uint64_t now = b04_p2_now_us();
    for (unsigned t=0; t<B04_LIVE_MAX; ++t) {
        T08Thread *th=&t08_times[t];
        uint64_t lost=t08_add(&th->lost,0);
        int used=snprintf(line,sizeof(line),"T08_TIME us=%llu tid=%u lost=%llu",
                          (unsigned long long)now,t,(unsigned long long)lost);
        int any=0;
        for (unsigned i=0; i<T08_COUNT; ++i) {
            T08Totals *x=&th->sum[i];
            uint64_t n=t08_add(&x->n,0);
            if (!n) continue;
            if (used < 0 || (size_t)used+96u >= sizeof(line)) {
                t08_emit(line);
                used=snprintf(line,sizeof(line),"T08_TIME us=%llu tid=%u lost=%llu",
                              (unsigned long long)now,t,(unsigned long long)lost);
            }
            used+=snprintf(line+used,sizeof(line)-(size_t)used," %s=%llu/%llu/%llu",
                           names[i],(unsigned long long)n,(unsigned long long)t08_add(&x->incl,0),
                           (unsigned long long)t08_add(&x->self,0));
            any=1;
        }
        if (any || lost) t08_emit(line);
    }
}
