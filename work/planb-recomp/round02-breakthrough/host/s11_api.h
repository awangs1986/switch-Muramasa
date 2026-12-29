#pragma once
#include <stdint.h>
/* Separate producer and consumer receipts. Never add a synthetic submission. */
enum {
    S11_PUBLISH, S11_DIRECT, S11_UPLOAD, S11_SLOT, S11_READY,
    S11_PUMP, S11_ACQUIRE, S11_GOT, S11_SUBMIT, S11_SKIP,
    S11_FAIL, S11_FALLBACK, S11_STATES, S11_WAIT, S11_TID, S11_N
};
enum {
    S11_SHAPE=1, S11_CLOSED, S11_BUSY, S11_FULL, S11_FLUSH,
    S11_RESIDENT, S11_CANVAS
};
#ifdef __SWITCH__
void b04_s11_stamp(unsigned seq,unsigned field,uint64_t value);
#endif
