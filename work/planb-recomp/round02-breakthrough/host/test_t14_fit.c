/* Portable placement test. Run in a Windows developer prompt. Uses an
 * independent linear reference, no game input, graphics or system heap. */
#include <stdint.h>
#include <string.h>
#include <stdio.h>
typedef struct { uint32_t guest_va,guest_size; int used,active; } GuestHeapAlloc;
#include "t14_fit.h"

enum { SLOTS=512, BASE=0x400000, LIMIT=BASE+0x800000 };
static GuestHeapAlloc allocs[SLOTS];
static uint16_t order[SLOTS];
static unsigned n;
static uint32_t random_state=0xa1bcdef0u;
static uint32_t next_value(void)
{
    random_state^=random_state<<13;
    random_state^=random_state>>17;
    random_state^=random_state<<5;
    return random_state;
}
static T14Choice reference(unsigned size)
{
    T14Choice result={0};
    unsigned candidate=BASE,j=0,i=0;
    for (;i<n;++i) {
        const GuestHeapAlloc *a=allocs+order[i];
        if (a->guest_va-candidate>=size) break;
        candidate=a->guest_va+a->guest_size;
    }
    if (candidate>LIMIT || size>LIMIT-candidate) return result;
    while (j<SLOTS && allocs[j].used) ++j;
    if (j<SLOTS) {
        result.va=candidate;result.slot=j;result.insert=i;
    }
    return result;
}
int main(void)
{
    T14Fit fit={0};
    unsigned calls=0,nonempty=0,failed=0,release=0;
    uint64_t saved=0,skipped=0;
    unsigned sizes[]={16,256,272,608,1024,0x540,0x580,0x9f80,0x9f80,0x9f80,
                      6144,0x4000,0x240040,0x248000,0x3ffff0,0x800000,0x800010};
    for (unsigned step=0;step<100000;++step) {
        if (step%10000u==0u) {
            n=0;
            memset(allocs,0,sizeof(allocs));
            memset(&fit,0,sizeof(fit));
        }
        if (n && (n==SLOTS || (step%10000u>=580u && next_value()%100u<43u))) {
            unsigned pos=next_value()%n,slot=order[pos];
            t14_fit_release(&fit,pos,slot);
            memmove(order+pos,order+pos+1u,(n-pos-1u)*sizeof(*order));
            --n;
            allocs[slot].active=allocs[slot].used=0;
            ++release;
            continue;
        }
        unsigned size=step%10000u<580u?128u:sizes[next_value()%(sizeof(sizes)/sizeof(*sizes))];
        if (next_value()%19u==0u) size=((next_value()%65536u)+1u)*16u;
        T14Choice fast=t14_fit_pick(&fit,allocs,order,n,SLOTS,BASE,LIMIT,size);
        T14Choice slow=reference(size);
        ++calls;
        if (fast.va!=slow.va || (slow.va &&
            (fast.slot!=slow.slot || fast.insert!=slow.insert))) {
            printf("T14_FIT_TEST step=%u count=%u mismatch=1\n",step,n);
            return 1;
        }
        if (!slow.va) {++failed;continue;}
        ++nonempty;
        saved+=fast.start;skipped+=fast.slot_start;
        GuestHeapAlloc *a=allocs+slow.slot;
        a->guest_va=slow.va;a->guest_size=size;
        a->used=1;a->active=(int)(next_value()&1u);
        memmove(order+slow.insert+1u,order+slow.insert,(n-slow.insert)*sizeof(*order));
        order[slow.insert]=(uint16_t)slow.slot;
        ++n;
        t14_fit_claim(&fit,size,slow.insert,slow.slot);
    }
    printf("T14_FIT_TEST calls=%u placed=%u full=%u released=%u ranges=%llu slots=%llu mismatch=0\n",
           calls,nonempty,failed,release,(unsigned long long)saved,(unsigned long long)skipped);
    return !release || !nonempty || !failed || !saved || !skipped;
}
