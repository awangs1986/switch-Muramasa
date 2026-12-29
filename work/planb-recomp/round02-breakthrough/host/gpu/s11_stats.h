#pragma once
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>

/* One producer (presenter), one consumer (monitor). Never wait for the
 * logger. Neither console locks nor a GPU buffer are part of a sample. */
enum { S11_M9_CAP=8, S11_M9_PERIOD=120 };
typedef struct {
    uint64_t gaps[S11_M9_PERIOD],cost[S11_M9_PERIOD],total,start;
    unsigned seq,skipped,ui,serial;
    char mode[32];
} S11Batch;
typedef struct {
    atomic_uint head,tail;
    S11Batch slots[S11_M9_CAP];
} S11Queue;

static int s11_put(S11Queue *q,const S11Batch *b)
{
    unsigned h=atomic_load_explicit(&q->head,memory_order_relaxed);
    unsigned t=atomic_load_explicit(&q->tail,memory_order_acquire);
    if(h-t>=S11_M9_CAP)return 0;
    q->slots[h%S11_M9_CAP]=*b;
    atomic_store_explicit(&q->head,h+1u,memory_order_release);
    return 1;
}
static int s11_get(S11Queue *q,S11Batch *b)
{
    unsigned t=atomic_load_explicit(&q->tail,memory_order_relaxed);
    if(t==atomic_load_explicit(&q->head,memory_order_acquire))return 0;
    *b=q->slots[t%S11_M9_CAP];
    atomic_store_explicit(&q->tail,t+1u,memory_order_release);
    return 1;
}
