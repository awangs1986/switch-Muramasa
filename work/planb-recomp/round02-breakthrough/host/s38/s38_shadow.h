#ifndef S38_SHADOW_H
#define S38_SHADOW_H
#include "s38_plan.h"

/* One session per owner thread and immutable source. Borrowed plan bytes
   must outlive the session. Never compare across object generations. */
typedef struct {
    S38Plan plan;
    uint64_t generation;
    uint64_t checked, missed, mismatched, invalidated;
    int active;
} S38Shadow;

int s38_shadow_start(S38Shadow *state, const uint8_t *blob, size_t bytes,
                     uint32_t abi, uint32_t length, const uint8_t digest[32],
                     uint64_t generation);

/* Observe only AFTER the original operation. No candidate or control-flow
   decision is returned to the engine. Generation 0 means unknown/unsafe.
   A caller losing proof of immutability must invalidate before freeing bytes. */
void s38_shadow_note(S38Shadow *state, uint64_t before, uint64_t after,
                     const S38Row *actual);
void s38_shadow_invalidate(S38Shadow *state);
#endif
