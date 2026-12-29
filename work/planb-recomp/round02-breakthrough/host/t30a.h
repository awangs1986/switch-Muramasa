/* PLANB T30-A: opt-in lifted-block stack translation window.
 *
 * The generator post-pass (b04_t30a_translate_apply.py) emits an alternate
 * body for one hot lifted function.  The original body stays intact as the
 * fallback.  When the opt-in marker/env switch is absent, b04_t30a_take()
 * is one plain-global load and the original body runs unchanged.
 *
 * t30a_ptr() only shortens the address resolution for constant-offset guest
 * stack operands inside that alternate body.  It never caches data, never
 * changes a mapping, and falls back to the original b04_mem_ptr() when the
 * stack window, alignment, bookkeeping or watch state is not proven safe. */
#ifndef B04_T30A_H
#define B04_T30A_H
#include <stdint.h>
#include <stddef.h>

typedef struct { uint32_t start, bytes; uint8_t *base; } T30ASpan;
extern int b04_t30a_on;
int b04_t30a_take_slow(void);
uint8_t *b04_t30a_slow(uint32_t va, unsigned width);
void b04_t30a_init(void);
void b04_t30a_report(void);
void b04_t30a_stack_register(unsigned tid, uint32_t guest_stack, uint32_t size);
void b04_t30a_stack_unregister(unsigned tid);
T30ASpan b04_t30a_stack_span(void);

static B04_ALWAYS_INLINE int b04_t30a_take(void)
{
    if (!b04_t30a_on) return 0;
    return b04_t30a_take_slow();
}

static B04_ALWAYS_INLINE uint8_t *b04_t30a_ptr(T30ASpan s, uint32_t va,
                                                unsigned width)
{
    uint32_t off = va - s.start;
    if (likely(s.base != NULL && off < s.bytes && width <= s.bytes - off &&
               (va & (width - 1u)) == 0u && !b04_mem_bookkeeping)) {
        return s.base + off;
    }
    return b04_t30a_slow(va, width);
}
#endif
