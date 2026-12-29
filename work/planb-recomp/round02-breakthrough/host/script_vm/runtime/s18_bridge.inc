#include "s18_plans.h"

/* The worker owns its own plans and bounds. Nothing is shared with the
 * bound story object. Every live lookup, callback and write still occurs. */
static unsigned s18_mode,s18_trace;
/* S23 never enables syntax plans. The old S18 option retains its original
 * behaviour. A mixed request is flagged and excluded from comparisons. */
static unsigned s23_bound_request,s23_worker_bound_mode;
static S18Plans s18_worker;
static volatile uint32_t s18_scan,s18_ok,s18_accept,s18_guest,s18_bounds,s18_shadows,s18_errors;
static volatile uint64_t s18_scan_us,s18_fast_us,s18_guest_us,s18_gbal_us,s18_compare;

static inline uint64_t s18_time(void)
{
    return s18_trace && b04_thread_id==4?b04_p2_now_us():0;
}
static inline void s18_stop(uint64_t start,volatile uint64_t *ticks)
{
    if(start)t08_add(ticks,b04_p2_now_us()-start);
}
static void s18_start(void)
{
    s18_mode=t14_switch_mode("sdmc:/muramasa/b04-s18.txt","B04_S18");
    s23_bound_request=t14_switch_mode("sdmc:/muramasa/b04-s23-bounds.txt","B04_S23_BOUNDS");
    s23_worker_bound_mode=s18_mode?s18_mode:s23_bound_request;
    s18_trace=t14_switch_mode("sdmc:/muramasa/b04-s18-profile.txt","B04_S18_PROFILE");
    s18_worker.verify=(s18_mode==2u);
}

static void s18_finish(void)
{
    if(!s18_mode && !s18_trace && !s23_bound_request)return;
    char line[240];
    if(s23_bound_request){
        snprintf(line,sizeof line,"S23_BOUND request=%u active=%u plans=%u conflict=%u",
                 s23_bound_request,s23_worker_bound_mode,s18_mode,(unsigned)(s18_mode!=0u));
        b04_sw_evidence(line);
    }
#define S18_READ(x) ((unsigned)b04_t26_ld32(&(x)))
#define S18_TIME(x) ((unsigned long long)t08_add(&s18_##x,0))
    snprintf(line,sizeof line,
        "S18_PLAN mode=%u tried=%u hit=%u miss=%u stored=%u checked=%u bad=%u bounds=%u shadows=%u errors=%u compared=%llu",
        s18_mode,S18_READ(s18_worker.tried),S18_READ(s18_worker.hit),S18_READ(s18_worker.miss),
        S18_READ(s18_worker.stored),S18_READ(s18_worker.checked),S18_READ(s18_worker.bad),
        S18_READ(s18_bounds),S18_READ(s18_shadows),S18_READ(s18_errors),S18_TIME(compare));
    b04_sw_evidence(line);
    if(s18_trace){
        snprintf(line,sizeof line,
            "S18_WORK calls=%u scanned=%u direct=%u guest=%u scan_us=%llu fast_us=%llu guest_us=%llu gbal_us=%llu",
            S18_READ(s18_scan),S18_READ(s18_ok),S18_READ(s18_accept),S18_READ(s18_guest),
            S18_TIME(scan_us),S18_TIME(fast_us),S18_TIME(guest_us),S18_TIME(gbal_us));
        b04_sw_evidence(line);
    }
#undef S18_TIME
#undef S18_READ
}
