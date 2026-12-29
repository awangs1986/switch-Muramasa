/* Build as an independent console program in the Windows developer
 * prompt. No application state, system timer or game data is involved. */
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>

enum { T14_GATE_CAP=48 };
static uint64_t fake_time;
static unsigned lines;
static uint64_t b04_p2_now_us(void) { return fake_time; }
static int b04_t04r_thread_tick(uint64_t *out) { *out=fake_time/2u; return 1; }
static void t08_emit(const char *s) { assert(strstr(s,"T14_COST")==s); ++lines; }
#include "t14_cost.inc"

static T14CostTrace state[2];
int main(void)
{
    assert(!b04_t14_cost_enter(3,1,2,1));
    t14_costs=state;
    assert(!t14_cost_thread(4));
    fake_time=10;
    t14_cost_reset(3,0,18);
    fake_time=12;
    unsigned a=b04_t14_cost_enter(3,0x1234,0x10,1);
    fake_time=22;
    unsigned b=b04_t14_cost_enter(3,0x5678,0x11,2);
    fake_time=33;
    b04_t14_cost_leave(3,b);
    fake_time=38;
    b04_t14_cost_leave(3,a);
    fake_time=40;
    t14_cost_finish(3);
    T14Summary *r=&state[0].result[0];
    assert(!r->errors && r->n==2 && r->frames==2 && r->nested==0);
    assert(r->best[0].ticks==15 && r->best[1].ticks==11);
    assert(r->total==30 && r->cpu==15 && r->available && r->root==4 && !r->remainder);
    t14_cost_report(3,0,18,2,1);
    assert(lines==3);
    /* Reset inside an outstanding call and return in a later interval. */
    t14_cost_reset(3,1,19);
    a=b04_t14_cost_enter(3,0x10,0x12,2);
    fake_time=50;
    t14_cost_reset(3,1,19);
    b=b04_t14_cost_enter(3,0x11,0x13,1);
    fake_time=55;
    b04_t14_cost_leave(3,a);
    assert(state[0].depth==1);
    fake_time=70;
    t14_cost_finish(3);
    b04_t14_cost_leave(3,b);
    r=&state[0].result[1];
    assert(r->n==1 && r->nested==1 && r->best[0].target==0x11 && r->best[0].ticks==20 && !r->errors);
    /* Recursive calls count a tick once; mixed callers clear the hint. */
    fake_time=71;
    t14_cost_reset(5,0,26);
    a=b04_t14_cost_enter(5,0x22,0x10,1);
    fake_time=75;
    b=b04_t14_cost_enter(5,0x22,0x11,1);
    fake_time=81;
    b04_t14_cost_leave(5,b);
    fake_time=85;
    b04_t14_cost_leave(5,a);
    t14_cost_finish(5);
    r=&state[1].result[0];
    assert(!r->errors && r->n==1 && r->best[0].calls==2 && r->best[0].ticks==14 && !r->best[0].caller);
    fake_time=90;
    t14_cost_reset(3,2,28);
    for (unsigned i=1;i<=50u;++i) {
        a=b04_t14_cost_enter(3,i*64,0x50,1);
        fake_time+=i;
        b04_t14_cost_leave(3,a);
    }
    t14_cost_finish(3);
    r=&state[0].result[2];
    assert(!r->errors && r->n==12 && r->targets==50 && r->total==1275 && r->best[0].ticks==50);
    assert(r->best[11].ticks==39 && r->remainder==741);
    fake_time=2000;
    t14_cost_reset(3,3,22);
    for (unsigned i=0;i<T14_COST_DEPTH+1u;++i)
        b04_t14_cost_enter(3,3,3,1);
    t14_cost_finish(3);
    assert(state[0].result[3].errors>0);
    t14_cost_reset(3,4,36);
    assert(!b04_t14_cost_enter(3,1,1,2));
    puts("T14_COST_TEST nested=1 reset=1 clipped=1 recurse=1 top12=1 capacity=1 errors=0");
    return 0;
}
