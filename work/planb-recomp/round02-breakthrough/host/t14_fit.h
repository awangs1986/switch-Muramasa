/* First-fit hints, no new allocator. State belongs to the existing heap
 * lock. A hint (minimum,through) proves that no gap *before the end* of
 * the first 'through' reserved ranges fits any size >= minimum. Only a
 * successful first-fit insertion supplies a new proof. Inserting another
 * allocation anywhere cannot make a gap larger, so an unchanged count
 * remains conservative. Removing position i can coalesce both neighboring
 * holes, so clamp every bound to i, the prefix before the new hole.
 * Size classes only select replacement slots. Consult the exact minimum,
 * not the logarithmic class. No cached native pointer or stale guest VA. */
#pragma once
#include <stdint.h>
#include <string.h>
typedef struct {
    struct { uint32_t minimum,through; } hint[32];
    unsigned first_slot;
} T14Fit;

typedef struct {
    uint32_t va;
    unsigned slot,start,insert,slot_start;
} T14Choice;

static unsigned t14_fit_class(uint32_t n)
{
    unsigned k=0;
    while (n>1u) {n>>=1u;++k;}
    return k;
}
static void t14_fit_claim(T14Fit *state,uint32_t size,unsigned position,unsigned slot)
{
    unsigned k=t14_fit_class(size);
    state->hint[k].minimum=size;
    state->hint[k].through=position+1u;
    state->first_slot=slot+1u;
}
static void t14_fit_release(T14Fit *state,unsigned position,unsigned slot)
{
    for (unsigned i=0;i<32u;++i) {
        if (state->hint[i].through>position) state->hint[i].through=position;
    }
    if (slot<state->first_slot) state->first_slot=slot;
}
/* The caller supplies the same page-aligned request as the original.
 * Slots including not-yet-active reservations participate in first-fit.
 * Zero VA is a refusal. The caller can still try the original search. */
static T14Choice t14_fit_pick(const T14Fit *state,const GuestHeapAlloc *slots,
                              const uint16_t *sorted,unsigned count,unsigned cap,
                              uint32_t base,uint32_t limit,uint32_t size)
{
    T14Choice r={0};
    if (!size || !base || base>=limit || count>cap || state->first_slot>cap) return r;
    for (unsigned k=0;k<32u;++k) {
        if (state->hint[k].minimum && state->hint[k].minimum<=size &&
            state->hint[k].through>r.start) r.start=state->hint[k].through;
    }
    if (r.start>count) return r;
    uint32_t candidate=base;
    if (r.start) {
        unsigned index=sorted[r.start-1u];
        if (index>=cap) return r;
        const GuestHeapAlloc *a=slots+index;
        if (!a->used || a->guest_va<base || a->guest_va>=limit ||
            !a->guest_size || a->guest_size>limit-a->guest_va) return r;
        candidate=a->guest_va+a->guest_size;
    }
    unsigned i=r.start;
    for (;i<count;++i) {
        unsigned index=sorted[i];
        if (index>=cap) return r;
        const GuestHeapAlloc *a=slots+index;
        if (!a->used || a->guest_va<candidate || a->guest_va>=limit ||
            !a->guest_size || a->guest_size>limit-a->guest_va) return r;
        if (size<=a->guest_va-candidate) break;
        candidate=a->guest_va+a->guest_size;
    }
    if (size>limit-candidate) return r;
    r.slot_start=state->first_slot;
    for (unsigned j=r.slot_start;j<cap;++j) if (!slots[j].used) {
        r.va=candidate;r.slot=j;r.insert=i;
        break;
    }
    return r;
}
