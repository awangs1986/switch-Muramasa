/* Alternate intra-call scheduler. All three participants draw from one
 * monotonically advancing row index. A slow presenter can borrow Core 1
 * without stranding one third of a layer. Each fetch owns disjoint rows;
 * join both worker states before releasing any source or destination.
 * Each worker owns its own accounting, read by the caller only after join. */
typedef struct {
    atomic_uint next;
    unsigned chunk;
    uint64_t chunks[3];
    uint64_t empty[3];
} T14Team;
static T14Team t14_team;
static void t14_dispatch_rows(unsigned participant,unsigned first,unsigned end)
{
    if (!t14_team.chunk) {
        t14_bands_run(first,end);
        return;
    }
    unsigned count=0;
    unsigned size=t14_team.chunk;
    for (;;) {
        unsigned y=atomic_fetch_add_explicit(&t14_team.next,size,memory_order_relaxed);
        if (y>=GH) break;
        unsigned last=y+size;
        t14_bands_run(y,last<GH?last:GH);
        ++count;
    }
    t14_team.chunks[participant]+=count;
    if (!count) ++t14_team.empty[participant];
}
static void t14_team_report(void)
{
    if (!t14_team.chunk) return;
    char line[240];
    snprintf(line,sizeof(line),"T14_TEAM chunk=%u main=%llu help1=%llu help2=%llu "
             "empty0=%llu empty1=%llu empty2=%llu",
             t14_team.chunk,(unsigned long long)t14_team.chunks[0],
             (unsigned long long)t14_team.chunks[1],(unsigned long long)t14_team.chunks[2],
             (unsigned long long)t14_team.empty[0],(unsigned long long)t14_team.empty[1],
             (unsigned long long)t14_team.empty[2]);
    b04_sw_evidence(line);
}
