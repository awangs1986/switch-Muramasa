#pragma once
#include "t39_fast_eval.h"

/* Owner-provided, bounded, single-thread parser state. No runtime value,
 * callback result, object, variable address or input pointer is retained.
 * Both public t39_fe_eval and t39_fe_validate keep their uncached ABI. */
enum { S18_SLOTS=128, S18_BYTES=192, S18_NODES=16 };
typedef struct {
    uint32_t len,count;
    char input[S18_BYTES];
    unsigned char stmt[24],nodes[32*S18_NODES];
} S18Plan;
typedef struct {
    S18Plan plan[S18_SLOTS];
    unsigned verify;
    volatile uint32_t tried,hit,miss,stored,checked,bad;
} S18Plans;

int s18_eval(S18Plans *plans,const T39FeHost *host,const char *src,size_t len,T39FeResult *out);
