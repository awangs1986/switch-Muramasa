#include "ref_trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned g_checks;

static void check(int cond, const char *msg)
{
    ++g_checks;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        exit(1);
    }
}

static RefEvent make_cfg_event(RefTrace *t, uint64_t raw_obj, uint32_t caller,
                               uint32_t bytes, uint64_t digest, uint32_t stmt,
                               uint32_t eff_before, uint32_t eff_after)
{
    RefEvent e;
    memset(&e, 0, sizeof(e));
    e.entry = REF_ENTRY_CFG_PARSE_473280;
    e.caller_site = caller;
    e.logical_obj_id = ref_trace_map_obj(t, raw_obj);
    e.instance_id = e.logical_obj_id;
    e.generation = 1u;
    e.input_bytes = bytes;
    e.input_digest = digest;
    e.clock_source = REF_CLK_REPLAY;
    e.effect_order = eff_after;
    e.origin.script_id = 1u;
    e.origin.source_offset = 0u;
    e.origin.converted_offset = 0u;
    e.origin.statement_no = stmt;
    e.before.effect_count = eff_before;
    e.after.effect_count = eff_after;
    return e;
}

int main(void)
{
    RefTrace t;
    ref_trace_init(&t, 1);

    /* Case 1: T31 twin 162096-byte inputs with identical digest but distinct
     * logical objects and caller sites (0x004729AC vs 0x0047051A). */
    static const char sample_a[] = "SYNTH_162K_PAYLOAD_DIGEST";
    uint64_t d162 = ref_trace_fnv64(sample_a, sizeof(sample_a) - 1u);
    RefEvent e1 = make_cfg_event(&t, 0x00A10000u, 0x004729ACu, 162096u, d162, 1u, 0u, 3u);
    RefEvent e2 = make_cfg_event(&t, 0x00B20000u, 0x0047051Au, 162096u, d162, 1u, 3u, 6u);
    check(ref_trace_record(&t, &e1) == 1, "record twin A");
    check(ref_trace_record(&t, &e2) == 1, "record twin B");
    const RefEvent *r0 = ref_trace_at(&t, 0u);
    const RefEvent *r1 = ref_trace_at(&t, 1u);
    check(r0 && r1, "read back twins");
    check(r0->logical_obj_id == 1u && r1->logical_obj_id == 2u, "distinct logical IDs");
    check(ref_trace_same_key_diff_obj(r0, r1) == 1, "detect same content diff object");
    check(r0->seq == 1u && r1->seq == 2u, "monotonic seq");
    check(r0->after.effect_count == 3u && r1->before.effect_count == 3u, "context before/after preserved");

    /* Case 2: distinct 371896-byte large input */
    static const char sample_big[] = "SYNTH_372K_LARGE_INPUT";
    uint64_t d372 = ref_trace_fnv64(sample_big, sizeof(sample_big) - 1u);
    RefEvent e3 = make_cfg_event(&t, 0x00C30000u, 0x0047051Au, 371896u, d372, 2u, 6u, 181u);
    check(ref_trace_record(&t, &e3) == 1, "record 371896");
    check(ref_trace_same_key_diff_obj(r0, ref_trace_at(&t, 2u)) == 0, "distinct input not twin");

    /* Case 3: dynamic branch + first-line show + wait + advance at 0x438820 */
    RefEvent br;
    memset(&br, 0, sizeof(br));
    br.entry = REF_ENTRY_BRANCH;
    br.caller_site = 0x00438820u;
    br.logical_obj_id = r0->logical_obj_id;
    br.instance_id = 1u;
    br.generation = 1u;
    br.clock_source = REF_CLK_REPLAY;
    br.branch_value = 1;
    br.origin.script_id = 2u;
    br.origin.statement_no = 10u;
    br.before.visible_flag = 1u;
    br.after.visible_flag = 1u;
    br.after.pc = 2u;
    check(ref_trace_record(&t, &br) == 1, "record branch");

    RefEvent show = br;
    show.entry = REF_ENTRY_ENGINE_CMD;
    show.origin.statement_no = 11u;
    show.effect_order = 182u;
    show.before.effect_count = 181u;
    show.after.effect_count = 182u;
    check(ref_trace_record(&t, &show) == 1, "record show");

    RefEvent wt = show;
    wt.entry = REF_ENTRY_WAIT;
    wt.origin.statement_no = 12u;
    check(ref_trace_record(&t, &wt) == 1, "record wait");

    RefEvent adv = wt;
    adv.entry = REF_ENTRY_ADVANCE;
    adv.origin.statement_no = 13u;
    check(ref_trace_record(&t, &adv) == 1, "record advance");
    check(t.dropped_events == 0u, "no drops before overflow");

    /* Case 4: disabled trace drops nothing and records nothing (A/B off mode) */
    RefTrace off;
    ref_trace_init(&off, 0);
    check(ref_trace_record(&off, &e1) == 0, "disabled does not record");
    check(off.count == 0u && off.dropped_events == 0u, "disabled leaves zero state");

    /* Case 5: ring overflow makes dropped_events explicitly visible */
    RefTrace full;
    ref_trace_init(&full, 1);
    for (uint32_t i = 0u; i < REF_TRACE_CAP; ++i) {
        check(ref_trace_record(&full, &e1) == 1, "fill ring");
    }
    check(ref_trace_record(&full, &e2) == 0, "overflow rejected");
    check(ref_trace_record(&full, &e3) == 0, "overflow rejected 2");
    check(full.count == REF_TRACE_CAP && full.dropped_events == 2u, "dropped_events visible");

    /* Case 6: raw object address mapping is stable & non-zero */
    check(ref_trace_map_obj(&t, 0x00A10000u) == 1u, "repeat raw obj maps to same logical id");
    check(ref_trace_map_obj(&t, 0u) == 0u, "null addr maps to 0");

    printf("REF_TRACE_TEST PASS checks=%u events=%u dropped_test=%llu\n",
           g_checks, t.count, (unsigned long long)full.dropped_events);
    return 0;
}
