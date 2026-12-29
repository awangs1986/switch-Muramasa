#ifndef S38_CAPTURE_H
#define S38_CAPTURE_H
#include "s38_plan.h"

/* Single owner, single immutable source generation. No guest pointers.
   Keep the storage alive through export. A failed note poisons the batch. */
typedef struct {
    S38Row *rows;
    uint32_t capacity, used, abi, size;
    uint64_t generation;
    uint8_t digest[32];
    int valid;
} S38Capture;
int s38_capture_begin(S38Capture *c, S38Row *storage, uint32_t capacity,
                      uint32_t abi, uint32_t source_size,
                      const uint8_t live_digest[32], uint64_t generation);
/* Pass an observed pure numeric output AFTER original execution. Unknown
   context/alias, mutation, missing bounds or an interrupted call: pass NULL. */
void s38_capture_note(S38Capture *c, uint64_t before, uint64_t after,
                      const S38Row *observed);
/* Stop recording before calling. Returns count of distinct rows or zero.
   Writes only to an isolated working directory, no caller-supplied paths.
   filename must have space for at least 128 bytes. Invalidates this capture. */
uint32_t s38_capture_export(S38Capture *c, uint64_t generation, char filename[128]);
#endif
