/* Thread 4 experiments. Compiled only by the regular Switch path.
   No thread migration, timer, event write, or cached script result. */
#include "s43.h"
enum { S43_SCAN=1, S43_YIELD=2, S43_VERIFY=4 };
static unsigned s43_mode;
static S43Gate s43_gate;
static uint32_t s43_generation, s43_closed, s43_repeat_n, s43_yields;
static uint32_t s43_eligible, s43_runs, s43_checked, s43_bad, s43_bytes, s43_chars;

#define S43_ADD(field,n) ((void)__atomic_fetch_add(&(field),(n),__ATOMIC_RELAXED))
#define S43_GET(field) __atomic_load_n(&(field),__ATOMIC_RELAXED)

/* Only the read-only mode is selectable after qualification. Retain the
   measured experiments in history, never enable them from a player file. */
static unsigned s43_selector(const char *buf)
{
    return !strcmp(buf,"verify") ? S43_VERIFY : 0u;
}
static void s43_start(void)
{
    char buf[16]={0};
    FILE *fp=fopen("sdmc:/muramasa/b04-s43.txt","rb");
    if (!fp) return;
    if (fgets(buf,sizeof buf,fp)) buf[strcspn(buf,"\r\n")]=0;
    fclose(fp);
    s43_mode=s43_selector(buf);
    if(!s43_mode && strcmp(buf,"off"))
        b04_sw_evidence("S43_DISABLED rejected experimental profile");
}

/* Caller holds the object lock. Use only the actual winning handle from
   the original scan. Never consume or clear a manual event here. */
static int s43_observe(unsigned count, unsigned all, uint32_t timeout,
                        unsigned first, unsigned loops, uint32_t token,
                        const B04GuestHandle *ev)
{
    int ok=0;
    if (s43_gate.gate && (unsigned)g_insn_pc==0x0047aaa6u &&
        count==20u && !all && timeout==UINT32_MAX && loops==1u &&
        first==5u && ev && ev->kind==B04_HANDLE_EVENT &&
        ev->event_manual && ev->event_signaled && ev->token==token) {
        const B04GuestHandle *gate=find_guest_handle(s43_gate.gate);
        ok=gate && gate->kind==B04_HANDLE_EVENT && !gate->event_signaled &&
            gate->serial==s43_gate.gate_serial;
    }
    if (!s43_repeat(&s43_gate,ok,S43_GET(s43_generation),
                    token,ok?ev->serial:0u)) return 0;
    S43_ADD(s43_repeat_n,1u);
    return (s43_mode&S43_YIELD)!=0u;
}
static void s43_note_edge(unsigned gate, unsigned valid,unsigned set,
                          unsigned before,uint32_t token,const B04GuestHandle *h)
{
    s43_edge(&s43_gate,gate,valid,set,before,(unsigned)b04_thread_id,
             token,valid?h->serial:0u);
    if(gate) __atomic_store_n(&s43_closed,s43_gate.gate,__ATOMIC_RELEASE);
}
static void s43_finish(void)
{
    if(!s43_mode)return;
    char line[240];
    snprintf(line,sizeof line,
        "S43 mode=%u repeat=%u yield=%u eligible=%u runs=%u checked=%u bad=%u bytes=%u chars=%u",
        s43_mode,S43_GET(s43_repeat_n),S43_GET(s43_yields),S43_GET(s43_eligible),S43_GET(s43_runs),
        S43_GET(s43_checked),S43_GET(s43_bad),S43_GET(s43_bytes),S43_GET(s43_chars));
    b04_sw_evidence(line);
}
