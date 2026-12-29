#pragma once
#include <stdint.h>

/* Only the first real script-owned reset is eligible. An unexpected
 * transition disables selection for the rest of this run. No reads of
 * guest memory and no writes to the actual gate, game clock or scheduler. */
enum { S24_OFF, S24_ARMED, S24_ACTIVE, S24_DONE, S24_ABANDONED };
typedef struct {
    uint32_t state,owner_token;
    uint64_t first, last;
} S24Window;

#if defined(__SWITCH__) || defined(S24_HOST_CHECK)
static inline unsigned s24_state(const S24Window *w)
{
    return __atomic_load_n(&w->state,__ATOMIC_ACQUIRE);
}

static inline int s24_move(S24Window *w,unsigned from,unsigned to)
{
    uint32_t expected=from;
    return __atomic_compare_exchange_n(&w->state,&expected,to,0,
                                        __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}

static inline void s24_edge(S24Window *w,unsigned tid,int set,int changed,
                            uint64_t stamp,uint32_t token)
{
    unsigned state=s24_state(w);
    if(state==S24_ARMED){
        if(!changed || set)return;
        if(tid!=3u || !token){
            (void)s24_move(w,S24_ARMED,S24_ABANDONED);
            return;
        }
        /* Gate mutations hold the engine's object lock. */
        w->owner_token=token;
        __atomic_store_n(&w->first,stamp,__ATOMIC_RELEASE);
        (void)s24_move(w,S24_ARMED,S24_ACTIVE);
        return;
    }
    if(state!=S24_ACTIVE)return;
    if(set || changed || token!=w->owner_token){
        unsigned next=(set && changed && tid==3u && token==w->owner_token)?S24_DONE:S24_ABANDONED;
        if(s24_move(w,S24_ACTIVE,next))
            __atomic_store_n(&w->last,stamp,__ATOMIC_RELEASE);
    }
}

static inline int s24_allowed(S24Window *w)
{
    /* The engine resolves variables before the first script-owned reset.
     * These calls are not transitions. Keep the reference lookup until
     * the real edge under the object lock, never arm from a lookup. */
    return s24_state(w)==S24_ACTIVE;
}
#endif

#ifdef __SWITCH__
/* Both include sites belong to b04_probe.c, like s16_begin/s16_end. */
static S24Window s24_window;
static unsigned s24_boot_req,s24_stream_req,s24_conflict;
#endif
