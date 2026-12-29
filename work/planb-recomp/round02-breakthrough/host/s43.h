#ifndef B04_S43_H
#define B04_S43_H
#include <stdint.h>
/* Only track the last successful manual slot-5 wait of the active worker.
   All fields below are protected by the existing object lock. */
typedef struct {
    uint32_t gate, gate_serial, worker, event, serial;
} S43Gate;

static inline void s43_edge(S43Gate *g, unsigned is_gate, unsigned valid,
                            unsigned set, unsigned before, unsigned tid,
                            uint32_t token, uint32_t serial)
{
    if (is_gate) {
        if (valid && !set && !before && tid == 3 && token &&
            token == g->gate && serial == g->gate_serial) return;
        *g=(S43Gate){0};
        if (valid && !set && before && tid == 3 && token && serial) {
            g->gate=token;
            g->gate_serial=serial;
        }
    } else if (token == g->event) {
        /* Even redundant SetEvent invalidates the previous observation. */
        g->event=0;
    }
}

static inline int s43_repeat(S43Gate *g, unsigned eligible, uint32_t gen,
                             uint32_t token, uint32_t serial)
{
    if (!eligible || !gen || !g->gate || !token || !serial || token==g->gate) {
        g->event=0;
        return 0;
    }
    int match=(gen==g->worker && token==g->event && serial==g->serial);
    g->worker=gen;
    g->event=token;
    g->serial=serial;
    return match;
}

/* Coalesce ordinary 414690 iterations on the original live allocation.
   Never retain an address or a match across invocations. Stop before
   semantic bytes and retain the last complete character in the old body. */
typedef struct { uint32_t bytes, chars; } S43Run;
static inline S43Run s43_run(const uint8_t *src, uint32_t size,
                              const uint8_t *lead, uint32_t quoted)
{
    uint32_t i=0,n=0,last=0;
    if(!src || !lead || size<4u) return (S43Run){0,0};
    while(i<size && i<4096u) {
        uint8_t c=src[i];
        if(!c || c=='"' || (!quoted &&
           (c=='/' || c=='\r' || c=='\n' || c=='{' || c=='}')))break;
        unsigned step=(lead[c]&4u)?2u:1u;
        if(size-i<=step || (step==2u && !src[i+1u]))break;
        last=i;
        i+=step;
        ++n;
    }
    if(n<4u)return (S43Run){0,0};
    return (S43Run){last,n-1u};
}
#endif
