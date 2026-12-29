/* Dirty pool rows are visited in ascending y. Keep one optional split
 * at the largest clean gap. At most two flushes, no per-row sorting.
 * The default single span is also used for dense and tiny updates. */
#ifndef B04_T25_FLUSH_H
#define B04_T25_FLUSH_H
#include <stdint.h>

typedef struct {
    uint32_t end, gap_start, gap_end;
} T25Flush;

static inline void t25_flush_add(T25Flush *s, uint32_t at, uint32_t end)
{
    if (s->end && at > s->end && at - s->end > s->gap_end - s->gap_start) {
        s->gap_start = s->end;
        s->gap_end = at;
    }
    if (end > s->end) s->end = end;
}

static inline int t25_flush_split(const T25Flush *s, uint32_t low, uint32_t high)
{
    /* Coordinates are 32-bit pixels. Pay for the second driver call only
     * if at least 64 KiB and at least 1/8 of this span would be skipped. */
    uint32_t gap = s->gap_end - s->gap_start;
    return s->gap_start > low && s->gap_end < high && gap >= 16384u &&
           gap >= (high - low) / 8u;
}
#endif
