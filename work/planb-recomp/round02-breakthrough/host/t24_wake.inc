/* A libnx private auto-clear signal is only a wake hint. A signal before
 * park stays pending, and a stale signal can only trigger a recheck.
 * The actual manual-reset bit under b04_obj_lock remains authoritative.
 * Only guest 2 waits here. No event allocation or wait under that lock. */
#ifdef __SWITCH__
static UEvent t24_frame_hint;
static volatile uint32_t t24_wake_failed;
static volatile uint32_t t24_wake_enabled;
static volatile uint32_t t24_parks_over50,t24_max_park_us;
static volatile uint32_t t24_park_count,t24_signal_count,t24_timeout_count;
static void t24_wake_report(void)
{
    if (!b04_atomic_load_acq_u32(&t24_wake_enabled)) return;
    char line[144];
    snprintf(line,sizeof(line),"T24_WAKE park=%u signal=%u timeout=%u error=%u over50=%u max_us=%u",
            b04_atomic_load_acq_u32(&t24_park_count),
            b04_atomic_load_acq_u32(&t24_signal_count),
            b04_atomic_load_acq_u32(&t24_timeout_count),
            b04_atomic_load_acq_u32(&t24_wake_failed),
            b04_atomic_load_acq_u32(&t24_parks_over50),
            b04_atomic_load_acq_u32(&t24_max_park_us));
    t08_emit(line);
}
static void t24_wake_signal(void)
{
    if (!t24_wake_enabled || b04_atomic_load_acq_u32(&t24_wake_failed)) return;
    b04_p2_atomic_add(&t24_signal_count,1u);
    ueventSignal(&t24_frame_hint);
}
static void t24_wake_park(void)
{
    /* Timeout only rechecks the event. It never returns a synthetic
     * success, timeout or cancellation to the guest. */
    b04_p2_atomic_add(&t24_park_count,1u);
    uint64_t start=armGetSystemTick();
    Result rc=waitSingle(waiterForUEvent(&t24_frame_hint),4000000ULL);
    uint32_t us=(uint32_t)((armGetSystemTick()-start)*5ull/96ull);
    if (us>50000u) b04_p2_atomic_add(&t24_parks_over50,1u);
    if (us>b04_atomic_load_acq_u32(&t24_max_park_us)) b04_atomic_store_u32(&t24_max_park_us,us);
    if (rc==KERNELRESULT(TimedOut)) b04_p2_atomic_add(&t24_timeout_count,1u);
    if (R_FAILED(rc) && rc!=KERNELRESULT(TimedOut))
        b04_atomic_store_u32(&t24_wake_failed,rc);
}
#endif
