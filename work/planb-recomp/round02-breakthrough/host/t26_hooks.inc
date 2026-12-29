/* PLANB T26 hooks.  Included in b04_probe.c after host/t25.inc and before the
 * wait wrappers, glyph hook, native image hooks and b04_probe_run.  Nothing
 * here runs unless the opt-in trace marker/env is present. */
#ifndef B04_T26_HOOKS_INC
#define B04_T26_HOOKS_INC

#include "host/t26_api.h"

static void do_set_event(B04PlatformCall *pc, uint32_t token);
static void do_reset_event(B04PlatformCall *pc, uint32_t token);
static void do_wait_for_multiple_objects(B04PlatformCall *pc);

static const char *const t26_phase_names[T26_PH_N] = {
    "npa_401360", "img_464DD8",
    "script_callback_462594", "script_path_462600", "script_eval_438820",
    "object_path_44C6F0", "text_465B10",
    "cfg_find_4743A0", "cfg_parse_473280", "cfg_block_474620",
    "cfg_tokens_4746F0", "cfg_apply_474920", "cfg_line_474420",
    "frame_init_4497F0", "frame_update_44B850", "frame_present_44B510",
    "scene_spawn_4489E0", "script_init_436990"
};
static const char *const t26_pc_bucket_names[T26_PC_N] = {
    "npa", "img", "cfg_find", "cfg_line", "cfg_parse", "cfg_block",
    "cfg_tokens", "cfg_apply", "cfg_other", "script_init", "scene_spawn",
    "frame_init", "frame_update", "frame_present", "gate_wait", "other"
};
static const uint32_t t26_pc_bucket_lo[T26_PC_N] = {
    0x00401360u, 0x00464DD8u, 0x004743A0u, 0x00474420u, 0x00473280u,
    0x00474620u, 0x004746F0u, 0x00474920u, 0x00474000u, 0x00436990u,
    0x004489E0u, 0x004497F0u, 0x0044B850u, 0x0044B510u, 0x0044B390u,
    0x00000000u
};
static const uint32_t t26_pc_bucket_hi[T26_PC_N] = {
    0x00401940u, 0x00464E14u, 0x00474420u, 0x0047460Du, 0x00473790u,
    0x004746E5u, 0x0047491Cu, 0x00474EF2u, 0x00475000u, 0x00437258u,
    0x00448DCAu, 0x00449926u, 0x0044BC83u, 0x0044B844u, 0x0044B506u,
    0xFFFFFFFFu
};

#ifdef __SWITCH__
#define T26_FILE_EVENTS "sdmc:/muramasa/b04-t26-events.csv"
#define T26_FILE_WAITS  "sdmc:/muramasa/b04-t26-waits.csv"
#define T26_FILE_FRAMES "sdmc:/muramasa/b04-t26-frames.csv"
#define T26_FILE_PHASES "sdmc:/muramasa/b04-t26-phases.csv"
#define T26_FILE_SAMPLES "sdmc:/muramasa/b04-t26-samples.csv"
#define T26_FILE_T04R   "sdmc:/muramasa/b04-t26-t04r.csv"
#else
#define T26_FILE_EVENTS "b04-t26-events.csv"
#define T26_FILE_WAITS  "b04-t26-waits.csv"
#define T26_FILE_FRAMES "b04-t26-frames.csv"
#define T26_FILE_PHASES "b04-t26-phases.csv"
#define T26_FILE_SAMPLES "b04-t26-samples.csv"
#define T26_FILE_T04R   "b04-t26-t04r.csv"
#endif

static int t26_read_on_option(const char *file, const char *env_name)
{
    char buf[32] = {0};
#ifdef __SWITCH__
    FILE *f = fopen((char *)file, "rb");
    (void)env_name;
    if (f != NULL) {
        if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
        fclose(f);
    }
#else
    const char *v = getenv(env_name);
    if (v != NULL && strlen(v) < sizeof(buf)) memcpy(buf, v, strlen(v) + 1u);
    (void)file;
#endif
    buf[strcspn(buf, "\r\n \t")] = 0;
    return buf[0] != 0 && strcmp(buf, "0") != 0 && strcmp(buf, "off") != 0;
}

static void b04_t26_evidence(const char *line)
{
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

#include "s11_trace.inc"
#include "s13_scope.inc"
#ifdef __SWITCH__
#include "s24_window.h"
#endif

/* ---- P1/P2 support state ------------------------------------------------- */
static uint64_t t26_fprev_tick, t26_fprev_draw, t26_fprev_pace, t26_fprev_sleep;
static uint64_t t26_fprev_gatewait, t26_fprev_gate;
static uint64_t t26_draw_accum_us;
static volatile uint64_t t26_pace_acc_us, t26_gatewait_acc_us, t26_sleep_acc_us;
static uint64_t t26_img_t0[T26_TIDS], t26_img_cpu0[T26_TIDS];
static uint32_t t26_img_cpuok[T26_TIDS], t26_img_depth[T26_TIDS];

static void b04_t26_phase_img_begin(void)
{
    int tid;
    if (!b04_t26_on) return;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid) || t26_img_depth[tid] != 0u) return;
    t26_img_depth[tid] = 1u;
    t26_img_t0[tid] = b04_t26_tick();
    t26_img_cpu0[tid] = 0;
    t26_img_cpuok[tid] = (uint32_t)b04_t04r_thread_tick(&t26_img_cpu0[tid]);
}

static void b04_t26_phase_img_end(void)
{
    int tid;
    uint64_t end;
    if (!b04_t26_on) return;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid) || t26_img_depth[tid] == 0u) return;
    t26_img_depth[tid] = 0u;
    end = b04_t26_tick();
    s11_stop(S11_IMAGE,t26_img_t0[tid]);
    b04_t26_phase_add(T26_PH_IMG_464DD8, t26_img_t0[tid], end,
                      t26_img_cpu0[tid], (int)t26_img_cpuok[tid]);
    if (end >= t26_img_t0[tid] &&
        end - t26_img_t0[tid] > 10ull * b04_t26_ticks_per_ms()) {
        b04_t26_event_push(T26_EV_PHASE_SLOW, 0x00464DD8u,
                           (uint32_t)g_insn_pc,
                           T26_PH_IMG_464DD8, 0u, 0u, 0u,
                           end - t26_img_t0[tid], 0u, 1);
    }
}

static void b04_t26_phase_npa_begin(uint64_t *t0, uint64_t *cpu0, int *cpu_ok)
{
    *t0 = 0; *cpu0 = 0; *cpu_ok = 0;
    if (!b04_t26_on) return;
    *t0 = b04_t26_tick();
    *cpu_ok = b04_t04r_thread_tick(cpu0);
}

static void b04_t26_phase_npa_end(uint64_t t0, uint64_t cpu0, int cpu_ok)
{
    uint64_t end;
    if (!b04_t26_on || !t0) return;
    end = b04_t26_tick();
    s11_stop(S11_NPA,t0);
    b04_t26_phase_add(T26_PH_NPA_401360, t0, end, cpu0, cpu_ok);
    if (end >= t0 && end - t0 > 10ull * b04_t26_ticks_per_ms()) {
        b04_t26_event_push(T26_EV_PHASE_SLOW, 0x00401360u,
                           (uint32_t)g_insn_pc,
                           T26_PH_NPA_401360, 0u, 0u, 0u,
                           end - t0, 0u, 1);
    }
}

/* Image wrappers in m16/images.inc and natimg/natimg.inc call these. */
#define t26_phase_img_begin() b04_t26_phase_img_begin()
#define t26_phase_img_end()   b04_t26_phase_img_end()

/* ---- P2 frame sampling --------------------------------------------------- */
void b04_t26_audio_snapshot(uint32_t underruns, uint32_t append_bad,
                            uint32_t inflight, uint64_t mix_max_us)
{
    t26_audio_underruns = underruns;
    t26_audio_append_bad = append_bad;
    t26_audio_inflight = inflight;
    t26_audio_mix_max_us = mix_max_us;
}

void b04_t26_frame_add_draw_us(uint64_t us)
{
    if (b04_t26_on && b04_thread_id == 2) t26_draw_accum_us += us;
}

void b04_t26_frame_wait_note(uint32_t pc, uint64_t begin_us, uint64_t end_us)
{
    if (!b04_t26_on || b04_thread_id != 2 || end_us <= begin_us) return;
    if (pc == 0x004809A2u) t26_pace_acc_us += end_us - begin_us;
    else if (pc == 0x0044B390u || pc == 0x0044B40Fu)
        t26_gatewait_acc_us += end_us - begin_us;
}

void b04_t26_frame_sleep_note(uint64_t us)
{
    if (b04_t26_on && b04_thread_id == 2 && us) t26_sleep_acc_us += us;
}

void b04_t26_frame_publish(uint32_t frame)
{
    T26FrameSnap *s;
    uint64_t now_tick, gate_ticks, dt_ticks = 0, dd = 0, dp = 0, ds = 0, dg = 0;
    uint64_t dgate = 0, cpu_raw = 0;
    uint32_t cpu_ok = 0;
    if (!b04_t26_on || t26_fsnap == NULL) return;
    now_tick = b04_t26_tick();
    s13_snap(frame);
    b04_s11_stamp(frame,S11_PUBLISH,now_tick);
    b04_s11_stamp(frame,S11_TID,(uint32_t)b04_thread_id);
    gate_ticks = b04_t26_closed_total_at(now_tick);
    if (t26_fprev_tick != 0u) {
        dt_ticks = now_tick - t26_fprev_tick;
        dd = t26_draw_accum_us >= t26_fprev_draw ? t26_draw_accum_us - t26_fprev_draw : 0u;
        dp = t26_pace_acc_us >= t26_fprev_pace ? t26_pace_acc_us - t26_fprev_pace : 0u;
        ds = t26_sleep_acc_us >= t26_fprev_sleep ? t26_sleep_acc_us - t26_fprev_sleep : 0u;
        dg = t26_gatewait_acc_us >= t26_fprev_gatewait ? t26_gatewait_acc_us - t26_fprev_gatewait : 0u;
        dgate = gate_ticks >= t26_fprev_gate ? gate_ticks - t26_fprev_gate : 0u;
    }
    t26_fprev_tick = now_tick;
    t26_fprev_draw = t26_draw_accum_us;
    t26_fprev_pace = t26_pace_acc_us;
    t26_fprev_sleep = t26_sleep_acc_us;
    t26_fprev_gatewait = t26_gatewait_acc_us;
    t26_fprev_gate = gate_ticks;
    s = &t26_fsnap[frame & (T26_FRAME_SLOTS - 1u)];
    b04_atomic_store_u32(&s->valid, 0u);
    s->frame = frame;
    s->publish_tick = now_tick;
    s->dt_ticks = dt_ticks;
    s->draw_us = dd;
    s->pace_us = dp;
    s->sleep_us = ds;
    s->gatewait_us = dg;
    s->gate_us = b04_t26_to_us(dgate);
    cpu_ok = (uint32_t)b04_t04r_thread_tick(&cpu_raw);
    s->cpu_raw = cpu_raw;
    s->cpu_ok = cpu_ok;
    s->gate_closed = (uint32_t)b04_t26_gate_is_closed();
    s->gate_tid = b04_t26_gate_tid();
    s->audio_underruns = t26_audio_underruns;
    s->audio_append_bad = t26_audio_append_bad;
    s->audio_inflight = t26_audio_inflight;
    s->audio_mix_max_us = t26_audio_mix_max_us;
    b04_atomic_store_u32(&s->valid, 1u);
}

void b04_t26_frame_submit(uint32_t seq, uint32_t hash,
                          uint64_t ready, uint64_t acquired,
                          uint64_t ended, int submitted)
{
    uint32_t n;
    T26FrameOut *o;
    const T26FrameSnap *s;
    uint64_t ready_tick = ready;
    if (!b04_t26_on || t26_fout == NULL) return;
    n = b04_atomic_load_acq_u32(&t26_fout_count);
    if (n >= T26_FRAME_CAP) { t26_fout_full = 2u; return; }
    o = &t26_fout[n];
    memset(o, 0, sizeof(*o));
    o->seq = seq;
    o->content_hash = hash;
    o->submitted = submitted ? 1u : 0u;
    o->ready_tick = ready_tick;
    o->acquired_tick = acquired;
    o->submit_tick = ended;
    o->pub_to_ready_us = (ready_tick > 0u) ? 0u : 0u;
    o->ready_to_submit_us = (ended >= ready_tick)
                                ? b04_t26_to_us(ended - ready_tick) : 0u;
    o->submit_us = (ended >= acquired)
                       ? b04_t26_to_us(ended - acquired) : 0u;
    s = &t26_fsnap[seq & (T26_FRAME_SLOTS - 1u)];
    if (b04_atomic_load_acq_u32(&s->valid) && s->frame == seq) {
        o->frame = s->frame;
        o->publish_tick = s->publish_tick;
        o->dt_ticks = s->dt_ticks;
        o->draw_us = s->draw_us;
        o->pace_us = s->pace_us;
        o->sleep_us = s->sleep_us;
        o->gatewait_us = s->gatewait_us;
        o->gate_us = s->gate_us;
        o->cpu_raw = s->cpu_raw;
        o->cpu_ok = s->cpu_ok;
        o->gate_closed_pub = s->gate_closed;
        o->gate_tid_pub = s->gate_tid;
        o->audio_underruns = s->audio_underruns;
        o->audio_append_bad = s->audio_append_bad;
        o->audio_inflight = s->audio_inflight;
        o->audio_mix_max_us = s->audio_mix_max_us;
        if (s->publish_tick && ready_tick >= s->publish_tick)
            o->pub_to_ready_us = b04_t26_to_us(ready_tick - s->publish_tick);
    }
    o->gate_closed_sub = (uint32_t)b04_t26_gate_is_closed();
    o->gate_tid_sub = b04_t26_gate_tid();
    b04_atomic_store_u32(&t26_fout_count, n + 1u);
    if (submitted) {
        uint64_t now = b04_t26_tick();
        if (b04_t26_ld32(&t26_story_started) &&
            b04_t26_ld32(&t26_first_frame_seq) == 0u) {
            b04_t26_st32(&t26_first_frame_seq, seq ? seq : 1u);
            t26_first_frame_tick = now;
        }
        if (b04_t26_ld32(&t26_gate_open_wait_frame) &&
            b04_t26_ld32(&t26_first_frame_gate_seq) == 0u) {
            b04_t26_st32(&t26_first_frame_gate_seq, seq ? seq : 1u);
            t26_first_frame_gate_tick = now;
            b04_t26_st32(&t26_gate_open_wait_frame, 0u);
        }
    }
}

void b04_t26_sample_pc(unsigned tid, uint32_t pc)
{
    uint32_t b;
    if (!b04_t26_on || tid >= T26_TIDS || pc == 0u) return;
    for (b = 0u; b < T26_PC_N; ++b) {
        if (pc >= t26_pc_bucket_lo[b] && pc < t26_pc_bucket_hi[b]) break;
    }
    if (b >= T26_PC_N) b = T26_PC_OTHER;
    ++t26_pc_samples[tid][b];
    ++t26_pc_total[tid];
}

/* ---- event mutation / gate state ---------------------------------------- */
static void b04_t26_event_mutation(int set, uint32_t token, int valid,
                                   int before, int after, int gate,
                                   uint64_t tick_in)
{
    uint32_t tid = (uint32_t)b04_thread_id;
    uint32_t caller = 0;
    uint32_t serial = 0;
    B04GuestHandle *h;
    if (!b04_t26_on) return;
    if (gate && valid) {
        if(before!=after)s11_edge(tid,set,tick_in);
        if (set) {
            if (b04_t26_ld32(&t26_gate_closed)) {
                uint64_t since = t26_gate_closed_since;
                if (tick_in > since) t26_gate_open_ticks += tick_in - since;
            }
            b04_t26_st32(&t26_gate_closed, 0u);
            t26_last_gate_open_tick = tick_in;
            ++t26_gate_opens;
            b04_t26_st32(&t26_gate_open_wait_frame, 1u);
            b04_t26_st32(&t26_first_frame_gate_seq, 0u);
        } else {
            b04_t26_st32(&t26_gate_closed, 1u);
            b04_t26_st32(&t26_gate_closer_tid, tid);
            t26_gate_closed_since = tick_in;
        }
    }
    if (!gate) {
        if (before == after) return;      /* redundant reset/set burst */
        if (!t26_watch_has(token)) return;
    }
    if (!b04_t26_read_guest32(g_esp, &caller)) caller = 0u;
    h = find_guest_handle(token);
    if (h != NULL) serial = h->serial;
    b04_t26_event_push(gate ? (set ? T26_EV_GATE_SET : T26_EV_GATE_RESET)
                            : (set ? T26_EV_EVENT_SET : T26_EV_EVENT_RESET),
                       (uint32_t)g_insn_pc, caller,
                       token, (uint32_t)(before ? 1u : 0u),
                       (uint32_t)(after ? 1u : 0u),
                       gate ? 1u : 0u, (uint64_t)serial, 0u, gate ? 1 : 0);
}

/* ---- thread generation / lifecycle -------------------------------------- */
static void b04_t26_thread_start(int tid, uint32_t start_va, uint32_t token)
{
    uint32_t gen;
    if (!b04_t26_on || !b04_t26_valid_tid(tid)) return;
    gen = b04_atomic_load_acq_u32(&t26_gen_next) + 1u;
    b04_atomic_store_u32(&t26_gen_next, gen);
    t26_thread_gen[tid] = gen;
    t26_thread_start_va[tid] = start_va;
    t26_thread_token[tid] = token;
    b04_t26_event_push(T26_EV_THREAD_START, 0u, 0u,
                       start_va, token, gen, 0u, 0u, 0u, 1);
}

static void b04_t26_thread_finish(int tid)
{
    if (!b04_t26_on || !b04_t26_valid_tid(tid)) return;
    b04_t26_event_push(T26_EV_THREAD_FINISH, 0u, 0u,
                       t26_thread_start_va[tid], t26_thread_token[tid],
                       t26_thread_gen[tid], 0u, 0u, 0u, 1);
}

/* ---- wait wrappers ------------------------------------------------------- */
static void t26_fill_handles(T26Wait *w, uint32_t count, uint32_t handles_va)
{
    uint32_t i, gate_tok, packed = 0u;
    gate_tok = b04_read32(0x00534818u);
    w->gate_token = gate_tok;
    for (i = 0u; i < count && i < 4u; ++i) {
        uint32_t token = 0u;
        B04GuestHandle *h;
        if (!b04_t26_read_guest32(handles_va + i * 4u, &token)) continue;
        w->tokens[i] = token;
        t26_watch_add(token);
        h = find_guest_handle(token);
        if (h != NULL) {
            w->hkinds[i] = (uint32_t)h->kind;
            w->serials[i] = h->serial;
            w->sigs[i] = (uint32_t)(h->event_signaled ? 1u : 0u);
            packed |= ((uint32_t)h->kind & 0xFu) << (i * 4u);
        } else {
            w->hkinds[i] = 15u;
            packed |= 15u << (i * 4u);
        }
        if (token != 0u && token == gate_tok) w->gate_in_handles = 1u;
    }
    w->kinds = packed;
}

static int b04_t26_wmo_begin(void)
{
    int tid;
    T26Wait *w;
    uint32_t count, handles_va, wait_all, ms, direct_ret = 0;
    if (!b04_t26_on) return 0;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) return 0;
    w = &t26_wctx[tid];
    memset(w, 0, sizeof(*w));
    count = b04_read32(g_esp + 4u);
    handles_va = b04_read32(g_esp + 8u);
    wait_all = b04_read32(g_esp + 12u);
    ms = b04_read32(g_esp + 16u);
    (void)b04_t26_read_guest32(g_esp, &direct_ret);
    if (t26_wfpend[tid].active) {
        w->wf_pc = 0x00480750u;
        w->wf_caller = t26_wfpend[tid].caller;
        w->wf_mask = t26_wfpend[tid].mask;
        w->wf_extra = t26_wfpend[tid].extra;
        w->wf_req_ms = t26_wfpend[tid].req_ms;
        t26_wfpend[tid].active = 0u;
    }
    if (ms == 0u) return 0;
    /* Detailed WMO trace is for the 0x480750 helper's 0x4809A2 call (and
     * any direct 0x448D3E/0x448D93 caller); other threads' tight polling
     * waits are covered by gate/thread/phase events instead of flooding the
     * bounded ring. */
    if ((uint32_t)g_insn_pc != 0x004809A2u && w->wf_caller == 0u) return 0;
    w->active = 1u;
    w->kind = 2u;
    w->tid = (uint32_t)tid;
    w->gen = b04_t26_gen_now();
    w->pc = (uint32_t)g_insn_pc;
    w->caller = direct_ret;
    w->count = count;
    w->wait_all = wait_all;
    w->req_ms = ms;
    w->entry_tick = b04_t26_tick();
    w->last_tick_entry = w->entry_tick;
    w->cpu_ok = (uint32_t)b04_t04r_thread_tick(&w->entry_cpu);
    w->gate_state_begin = (uint32_t)b04_t26_gate_is_closed();
    w->gate_tid_begin = b04_t26_gate_tid();
    if (w->wf_caller) w->caller = w->wf_caller;
    t26_fill_handles(w, count, handles_va);
    b04_t26_event_push(T26_EV_WMO_BEGIN, w->pc, w->caller,
                       count, wait_all, ms, w->kinds,
                       (uint64_t)w->wf_caller, 0u, 0);
    return 1;
}

static int b04_t26_smo_begin(uint32_t token, uint32_t ms)
{
    int tid;
    T26Wait *w;
    uint32_t direct_ret = 0, gate_tok;
    B04GuestHandle *h;
    if (!b04_t26_on) return 0;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) return 0;
    gate_tok = b04_read32(0x00534818u);
    /* Zero-timeout gate checks (0x44B3FD) are tight polls, not waits. */
    if (ms == 0u) return 0;
    if (!((token != 0u && token == gate_tok) ||
          (tid == 3 && (ms == UINT32_MAX || ms >= 25u)))) return 0;
    w = &t26_wctx[tid];
    memset(w, 0, sizeof(*w));
    (void)b04_t26_read_guest32(g_esp, &direct_ret);
    w->active = 1u;
    w->kind = 1u;
    w->tid = (uint32_t)tid;
    w->gen = b04_t26_gen_now();
    w->pc = (uint32_t)g_insn_pc;
    w->caller = direct_ret;
    w->count = 1u;
    w->req_ms = ms;
    w->entry_tick = b04_t26_tick();
    w->last_tick_entry = w->entry_tick;
    w->cpu_ok = (uint32_t)b04_t04r_thread_tick(&w->entry_cpu);
    w->gate_state_begin = (uint32_t)b04_t26_gate_is_closed();
    w->gate_tid_begin = b04_t26_gate_tid();
    w->gate_token = gate_tok;
    w->tokens[0] = token;
    if (token != 0u) t26_watch_add(token);
    w->gate_in_handles = (token != 0u && token == gate_tok) ? 1u : 0u;
    h = find_guest_handle(token);
    if (h != NULL) {
        w->hkinds[0] = (uint32_t)h->kind;
        w->serials[0] = h->serial;
        w->sigs[0] = (uint32_t)(h->event_signaled ? 1u : 0u);
        w->kinds = (uint32_t)h->kind & 0xFu;
    } else {
        w->hkinds[0] = 15u;
        w->kinds = 15u;
    }
    b04_t26_event_push(T26_EV_SMO_BEGIN, w->pc, w->caller,
                       token, ms, w->kinds, w->gate_in_handles,
                       (uint64_t)w->serials[0], 0u, 0);
    return 1;
}

static void t26_wait_internal_start(uint64_t deadline_tick)
{
    int tid;
    T26Wait *w;
    if (!b04_t26_on) return;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) return;
    w = &t26_wctx[tid];
    if (!w->active) return;
    w->start_tick = b04_t26_tick();
    w->last_tick_start = w->start_tick;
    w->deadline_tick = deadline_tick;
}

static void t26_wait_note_unlock(uint64_t commit0, uint64_t unlock0, uint64_t unlock1)
{
    int tid;
    T26Wait *w;
    if (!b04_t26_on) return;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) return;
    w = &t26_wctx[tid];
    if (!w->active) return;
    if (commit0) { w->last_tick_commit_end = unlock0; b04_t26_wait_tick(2, commit0, unlock0); }
    w->last_tick_unlock = unlock1;
    if (unlock0) b04_t26_wait_tick(3, unlock0, unlock1);
}

static void t26_wait_note_deadline(uint64_t t0, uint64_t t1, uint32_t slice_ms)
{
    int tid;
    T26Wait *w;
    if (!b04_t26_on || !t0 || t1 < t0) return;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) return;
    w = &t26_wctx[tid];
    if (!w->active) return;
    w->last_tick_deadline = t1;
    w->last_slice_ms = slice_ms;
    b04_t26_wait_tick(4, t0, t1);
}

static void t26_wait_note_loops(uint32_t loops)
{
    int tid;
    if (!b04_t26_on) return;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) return;
    if (t26_wctx[tid].active) t26_wctx[tid].loops = loops;
}

static void b04_t26_wait_end(uint32_t ret, int is_wmo)
{
    int tid;
    T26Wait *w;
    uint64_t end, cpu = 0;
    uint32_t seq, cpu_ok;
    T26WaitSlot *slot;
    if (!b04_t26_on) return;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) return;
    w = &t26_wctx[tid];
    if (!w->active) return;
    end = b04_t26_tick();
    cpu_ok = (uint32_t)b04_t04r_thread_tick(&cpu);
    w->return_tick = end;
    w->last_tick_return = end;
    w->elapsed = end >= w->entry_tick ? end - w->entry_tick : 0ull;
    if (cpu_ok && w->cpu_ok && cpu >= w->entry_cpu) w->return_cpu = cpu;
    else w->return_cpu = 0;
    w->cpu_ok = (cpu_ok && w->cpu_ok) ? 1u : 0u;
    w->ret = ret;
    w->timed_out = (ret == 0x102u) ? 1u : 0u;
    w->closer_at_end = b04_t26_gate_tid();
    w->same_thread = (w->closer_at_end == (uint32_t)tid) ? 1u : 0u;
    w->flags = (w->gate_state_begin ? 1u : 0u) |
               (w->same_thread ? 2u : 0u) |
               (w->wf_caller ? 4u : 0u) |
               (w->gate_in_handles ? 8u : 0u);
    b04_t26_event_push(is_wmo ? T26_EV_WMO_END : T26_EV_SMO_END,
                       w->pc, w->caller, w->count, w->wait_all,
                       w->req_ms, w->kinds, w->elapsed, ret, 0);
    if (t26_waits != NULL) {
        seq = ++t26_wait_local[tid];
        w->seq = seq;
        slot = t26_wait_slot((unsigned)tid, seq);
        b04_t26_st32(&slot->ver, seq * 2u + 1u);
        slot->w = *w;
        b04_t26_st32(&slot->ver, seq * 2u);
        b04_t26_st32(&t26_wait_seq[tid], seq);
    }
    w->active = 0u;
}

/* ---- monitor-thread batch writers --------------------------------------- */
static FILE *t26_f_events, *t26_f_waits, *t26_f_frames;
static int t26_events_bad, t26_waits_bad, t26_frames_bad;
static uint64_t t26_last_meta_tick;

/* Test-only CSV staging. Continue to drain the per-thread rings at the
 * usual cadence. The three fully buffered streams retain complete rows
 * until a buffer fills or the measured route finishes. No guest memory,
 * schedule, input or timing changes. Failed setup uses the old writes.
 * Each buffer belongs to one stream and outlives its fclose(). */
enum { S24_EVENTS, S24_WAITS, S24_FRAMES, S24_FILES };
static char *s24_csv[S24_FILES];
static int s24_csv_requested;
static unsigned s24_csv_mask;
static void s24_csv_init(FILE **out)
{
    static const unsigned mib[S24_FILES]={4u,6u,1u};
    if(!s24_csv_requested)return;
    unsigned i=out==&t26_f_events?S24_EVENTS:out==&t26_f_waits?S24_WAITS:S24_FRAMES;
    size_t n=(size_t)mib[i]*1024u*1024u;
    char *p=(char*)malloc(n);
    if(!p)return;
    if(setvbuf(*out,p,_IOFBF,n)!=0){free(p);return;}
    s24_csv[i]=p;
    s24_csv_mask|=1u<<i;
}

static int t26_open_csv(FILE **out, const char *path, const char *header,
                        int *failed, const char *tag)
{
    if (*out != NULL) return 1;
    if (*failed) return 0;
    *out = fopen(path, "wx");
    if (*out == NULL) {
        *failed = 1;
        b04_sw_evidence(tag);
        return 0;
    }
    s24_csv_init(out);
    fprintf(*out, "%s\n", header);
    return 1;
}

static void b04_t26_flush_events(void)
{
    unsigned tid;
    if (!b04_t26_on || t26_events == NULL) return;
    if (!t26_open_csv(&t26_f_events, T26_FILE_EVENTS,
        "seq,tick,dt,tid,gen,kind,pc,caller,a,b,c,d,val,ret,flags,gate_tid,cpu,cpu_ok",
        &t26_events_bad, "T26 events_open_failed")) return;
    for (tid = 0u; tid < T26_TIDS; ++tid) {
        uint32_t latest = b04_t26_ld32(&t26_event_seq[tid]);
        uint32_t sent = t26_event_sent[tid];
        while (sent < latest) {
            uint32_t exp = sent + 1u;
            T26EventSlot *slot = t26_ev_slot(tid, exp);
            uint32_t v = b04_t26_ld32(&slot->ver);
            T26Event e;
            if (v != exp * 2u) {
                if (latest - sent >= T26_EVENT_RING) {
                    uint32_t first = latest - T26_EVENT_RING + 1u;
                    if (first > sent + 1u) t26_event_overwritten += first - (sent + 1u);
                    sent = first - 1u;
                    t26_event_sent[tid] = sent;
                    continue;
                }
                break;
            }
            e = slot->ev;
            if (b04_t26_ld32(&slot->ver) != v) {
                ++t26_event_overwritten;
                ++sent;
                t26_event_sent[tid] = sent;
                continue;
            }
            fprintf(t26_f_events,
                    "%u,%llu,%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%u,%u,%u,%llu,%u\n",
                    e.seq, (unsigned long long)e.tick, (unsigned long long)e.dt,
                    e.tid, e.gen, e.kind, e.pc, e.caller,
                    e.a, e.b, e.c, e.d, (unsigned long long)e.val,
                    e.ret, e.flags, e.gate_tid,
                    (unsigned long long)e.cpu, (unsigned)(e.flags & 1u));
            sent = exp;
            t26_event_sent[tid] = sent;
        }
    }
    if ((!s24_csv[S24_EVENTS] && fflush(t26_f_events)) || ferror(t26_f_events)) {
        t26_events_bad = 1;
        b04_sw_evidence("T26 events_write_failed");
    }
}

static void t26_write_wait_csv(FILE *f, const T26Wait *w)
{
    fprintf(f, "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,",
            w->seq, w->kind, w->tid, w->gen, w->pc, w->caller,
            w->wf_pc, w->wf_caller, w->wf_mask, w->wf_extra);
    fprintf(f, "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,",
            w->wf_req_ms, w->count, w->wait_all, w->req_ms, w->kinds,
            w->tokens[0], w->tokens[1], w->tokens[2], w->tokens[3],
            w->serials[0]);
    fprintf(f, "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,",
            w->serials[1], w->serials[2], w->serials[3],
            w->hkinds[0], w->hkinds[1], w->hkinds[2], w->hkinds[3],
            w->sigs[0], w->sigs[1], w->sigs[2]);
    fprintf(f, "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,",
            w->sigs[3], w->gate_token, w->gate_in_handles,
            w->gate_state_begin, w->gate_tid_begin, w->closer_at_end,
            w->same_thread, w->loops, w->cv_waits, w->cv_timeouts);
    fprintf(f, "%u,%u,%u,%u,%u,%u,%u,%u,%u,",
            w->cv_skipped, w->cv_rc_last, w->last_slice_ms, w->ret,
            w->first_ready, w->cpu_ok, w->timed_out, w->flags,
            w->last_ready_mask);
    fprintf(f, "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,",
            (unsigned long long)w->entry_tick, (unsigned long long)w->start_tick,
            (unsigned long long)w->deadline_tick, (unsigned long long)w->return_tick,
            (unsigned long long)w->elapsed, (unsigned long long)w->entry_cpu,
            (unsigned long long)w->return_cpu, (unsigned long long)w->lock_total,
            (unsigned long long)w->lock_max, (unsigned long long)w->scan_total);
    fprintf(f, "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,",
            (unsigned long long)w->scan_max, (unsigned long long)w->commit_total,
            (unsigned long long)w->commit_max, (unsigned long long)w->unlock_total,
            (unsigned long long)w->unlock_max, (unsigned long long)w->deadline_total,
            (unsigned long long)w->deadline_max, (unsigned long long)w->cv_total,
            (unsigned long long)w->cv_max, (unsigned long long)w->cv_lock_total);
    fprintf(f, "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,",
            (unsigned long long)w->cv_lock_max, (unsigned long long)w->cv_wait_total,
            (unsigned long long)w->cv_wait_max, (unsigned long long)w->cv_unlock_total,
            (unsigned long long)w->cv_unlock_max, (unsigned long long)w->rescan_total,
            (unsigned long long)w->rescan_max, (unsigned long long)w->last_tick_entry,
            (unsigned long long)w->last_tick_start,
            (unsigned long long)w->last_tick_lock_before);
    fprintf(f, "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,",
            (unsigned long long)w->last_tick_lock_after,
            (unsigned long long)w->last_tick_scan_end,
            (unsigned long long)w->last_tick_commit_end,
            (unsigned long long)w->last_tick_unlock,
            (unsigned long long)w->last_tick_cv_entry,
            (unsigned long long)w->last_tick_cv_locked,
            (unsigned long long)w->last_tick_cv_before,
            (unsigned long long)w->last_tick_cv_after,
            (unsigned long long)w->last_tick_cv_unlock,
            (unsigned long long)w->last_tick_deadline);
    fprintf(f, "%llu\n", (unsigned long long)w->last_tick_return);
}

static void b04_t26_flush_waits(void)
{
    unsigned tid;
    if (!b04_t26_on || t26_waits == NULL) return;
    if (!t26_open_csv(&t26_f_waits, T26_FILE_WAITS,
        "seq,kind,tid,gen,pc,caller,wf_pc,wf_caller,wf_mask,wf_extra,wf_req_ms,"
        "count,wait_all,req_ms,kinds,tok0,tok1,tok2,tok3,ser0,ser1,ser2,ser3,"
        "hkind0,hkind1,hkind2,hkind3,sig0,sig1,sig2,sig3,gate_token,gate_in_handles,"
        "gate_state_begin,gate_tid_begin,closer_at_end,same_thread,loops,cv_waits,"
        "cv_timeouts,cv_skipped,cv_rc_last,last_slice_ms,ret,first_ready,cpu_ok,timed_out,"
        "flags,last_ready_mask,entry_tick,start_tick,deadline_tick,return_tick,elapsed,"
        "entry_cpu,return_cpu,lock_total,lock_max,scan_total,scan_max,commit_total,"
        "commit_max,unlock_total,unlock_max,deadline_total,deadline_max,cv_total,cv_max,"
        "cv_lock_total,cv_lock_max,cv_wait_total,cv_wait_max,cv_unlock_total,cv_unlock_max,"
        "rescan_total,rescan_max,last_tick_entry,last_tick_start,last_tick_lock_before,"
        "last_tick_lock_after,last_tick_scan_end,last_tick_commit_end,last_tick_unlock,"
        "last_tick_cv_entry,last_tick_cv_locked,last_tick_cv_before,last_tick_cv_after,"
        "last_tick_cv_unlock,last_tick_deadline,last_tick_return",
        &t26_waits_bad, "T26 waits_open_failed")) return;
    for (tid = 0u; tid < T26_TIDS; ++tid) {
        uint32_t latest = b04_t26_ld32(&t26_wait_seq[tid]);
        uint32_t sent = t26_wait_sent[tid];
        while (sent < latest) {
            uint32_t exp = sent + 1u;
            T26WaitSlot *slot = t26_wait_slot(tid, exp);
            uint32_t v = b04_t26_ld32(&slot->ver);
            T26Wait w;
            if (v != exp * 2u) {
                if (latest - sent >= T26_WAIT_RING) {
                    uint32_t first = latest - T26_WAIT_RING + 1u;
                    if (first > sent + 1u) t26_wait_overwritten += first - (sent + 1u);
                    sent = first - 1u;
                    t26_wait_sent[tid] = sent;
                    continue;
                }
                break;
            }
            w = slot->w;
            if (b04_t26_ld32(&slot->ver) != v) {
                ++t26_wait_overwritten;
                ++sent;
                t26_wait_sent[tid] = sent;
                continue;
            }
            t26_write_wait_csv(t26_f_waits, &w);
            sent = exp;
            t26_wait_sent[tid] = sent;
        }
    }
    if ((!s24_csv[S24_WAITS] && fflush(t26_f_waits)) || ferror(t26_f_waits)) {
        t26_waits_bad = 1;
        b04_sw_evidence("T26 waits_write_failed");
    }
}

static void b04_t26_flush_frames(void)
{
    uint32_t n, sent;
    static uint32_t t26_frame_sent;
    if (!b04_t26_on || t26_fout == NULL) return;
    if (!t26_open_csv(&t26_f_frames, T26_FILE_FRAMES,
        "index,seq,frame,content_hash,submitted,gate_closed_pub,gate_tid_pub,"
        "gate_closed_sub,gate_tid_sub,audio_underruns,audio_append_bad,audio_inflight,"
        "cpu_ok,publish_tick,ready_tick,acquired_tick,submit_tick,dt_ticks,draw_us,"
        "pace_us,sleep_us,gatewait_us,gate_us,pub_to_ready_us,ready_to_submit_us,"
        "submit_us,cpu_raw,audio_mix_max_us",
        &t26_frames_bad, "T26 frames_open_failed")) return;
    n = b04_atomic_load_acq_u32(&t26_fout_count);
    sent = t26_frame_sent;
    while (sent < n) {
        const T26FrameOut *o = &t26_fout[sent];
        fprintf(t26_f_frames,
            "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu,%llu,"
            "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
            sent, o->seq, o->frame, o->content_hash, o->submitted,
            o->gate_closed_pub, o->gate_tid_pub, o->gate_closed_sub,
            o->gate_tid_sub, o->audio_underruns, o->audio_append_bad,
            o->audio_inflight, o->cpu_ok,
            (unsigned long long)o->publish_tick, (unsigned long long)o->ready_tick,
            (unsigned long long)o->acquired_tick, (unsigned long long)o->submit_tick,
            (unsigned long long)o->dt_ticks, (unsigned long long)o->draw_us,
            (unsigned long long)o->pace_us, (unsigned long long)o->sleep_us,
            (unsigned long long)o->gatewait_us, (unsigned long long)o->gate_us,
            (unsigned long long)o->pub_to_ready_us,
            (unsigned long long)o->ready_to_submit_us,
            (unsigned long long)o->submit_us, (unsigned long long)o->cpu_raw,
            (unsigned long long)o->audio_mix_max_us);
        ++sent;
    }
    t26_frame_sent = sent;
    if ((!s24_csv[S24_FRAMES] && fflush(t26_f_frames)) || ferror(t26_f_frames)) {
        t26_frames_bad = 1;
        b04_sw_evidence("T26 frames_write_failed");
    }
}

static void b04_t26_meta_line(uint64_t now)
{
    char line[240];
    if (!b04_t26_on) return;
    if (t26_last_meta_tick && now >= t26_last_meta_tick &&
        now - t26_last_meta_tick < 5000ull * b04_t26_ticks_per_ms()) return;
    t26_last_meta_tick = now;
    snprintf(line, sizeof(line),
             "T26_META clock=%s ev_over=%llu ev_drop=%llu wait_over=%llu wait_drop=%llu "
             "first=%u first_gate=%u gate_opens=%u",
             b04_t26_clock,
             (unsigned long long)t26_event_overwritten,
             (unsigned long long)t26_event_dropped,
             (unsigned long long)t26_wait_overwritten,
             (unsigned long long)t26_wait_dropped,
             b04_t26_ld32(&t26_first_frame_seq),
             b04_t26_ld32(&t26_first_frame_gate_seq),
             b04_t26_ld32(&t26_gate_opens));
    b04_t26_evidence(line);
}

void b04_t26_flush(void)
{
    uint64_t now;
    b04_t27_flush();
    if (!b04_t26_on) return;
    b04_t26_flush_events();
    b04_t26_flush_waits();
    b04_t26_flush_frames();
    now = b04_t26_tick();
    b04_t26_meta_line(now);
}

static void b04_t26_close_files(void)
{
    FILE **stream[S24_FILES]={&t26_f_events,&t26_f_waits,&t26_f_frames};
    int *bad[S24_FILES]={&t26_events_bad,&t26_waits_bad,&t26_frames_bad};
    unsigned errors=0;
    for(unsigned i=0;i<S24_FILES;i++){
        FILE *f=*stream[i];
        if(!f)errors|=1u<<i;
        if(f){
            if(fflush(f) || ferror(f))*bad[i]=1;
            if(fclose(f))*bad[i]=1;
            *stream[i]=NULL;
        }
        free(s24_csv[i]);
        s24_csv[i]=NULL;
        if(*bad[i])errors|=1u<<i;
    }
    if(s24_csv_requested){
        char line[100];
        snprintf(line,sizeof line,"S24_CSV mask=%u errors=%u",s24_csv_mask,errors);
        b04_sw_evidence(line);
    }
}

static int t26_write_phases(void)
{
    static int done;
    FILE *f;
    unsigned tid, ph, b;
    if (done || !b04_t26_on) return 1;
    done = 1;
    f = fopen(T26_FILE_PHASES, "wx");
    if (f == NULL) {
        b04_sw_evidence("T26 phases_open_failed");
        return 0;
    }
    fprintf(f, "tid,ph,ph_name,calls,ticks,ms,max_ms,cpu_ok,cpu_ticks,cpu_ms\n");
    for (tid = 0u; tid < T26_TIDS; ++tid) {
        for (ph = 0u; ph < T26_PH_N; ++ph) {
            const T26PhaseAgg *a = &t26_phase[tid][ph];
            if (!a->calls) continue;
            fprintf(f, "%u,%u,%s,%llu,%llu,%.3f,%.3f,%u,%llu,%.3f\n",
                    tid, ph, t26_phase_names[ph],
                    (unsigned long long)a->calls,
                    (unsigned long long)a->ticks,
                    (double)b04_t26_to_us(a->ticks) / 1000.0,
                    (double)b04_t26_to_us(a->max_ticks) / 1000.0,
                    a->cpu_ok, (unsigned long long)a->cpu_delta,
                    (double)b04_t26_to_us(a->cpu_delta) / 1000.0);
        }
        for (b = 0u; b < T26_PC_N; ++b) {
            if (!t26_pc_samples[tid][b]) continue;
            fprintf(f, "%u,%u,pc_%s,0,0,0.000,0.000,0,0,0.000\n",
                    tid, 100u + b, t26_pc_bucket_names[b]);
        }
    }
    fclose(f);
    f = fopen(T26_FILE_SAMPLES, "wx");
    if (f != NULL) {
        fprintf(f, "tid,bucket,bucket_name,pc_lo,pc_hi,samples,total\n");
        for (tid = 0u; tid < T26_TIDS; ++tid) {
            for (b = 0u; b < T26_PC_N; ++b) {
                if (!t26_pc_samples[tid][b]) continue;
                fprintf(f, "%u,%u,%s,0x%08x,0x%08x,%u,%u\n",
                        tid, b, t26_pc_bucket_names[b],
                        t26_pc_bucket_lo[b], t26_pc_bucket_hi[b],
                        t26_pc_samples[tid][b], t26_pc_total[tid]);
            }
        }
        fclose(f);
    }
    f = fopen(T26_FILE_T04R, "wx");
    if (f != NULL) {
        fprintf(f, "tid,target,target_name,calls,incl_us,excl_us,abnormal,unpaired\n");
        for (tid = 0u; tid < T04R_THREADS; ++tid) {
            for (b = 0u; b < (unsigned)T04R_T_COUNT; ++b) {
                const T04RTgt *t = &t04r_tgt[tid][b];
                if (!t->calls && !t->unpaired) continue;
                fprintf(f, "%u,%u,%s,%llu,%llu,%llu,%llu,%llu\n",
                        tid, b, t04r_target_names[b],
                        (unsigned long long)t->calls,
                        (unsigned long long)t->incl_us,
                        (unsigned long long)t->excl_us,
                        (unsigned long long)t->abnormal,
                        (unsigned long long)t->unpaired);
            }
        }
        fclose(f);
    }
    return 1;
}

/* Route implementation is included after these helpers so it can reuse the
 * same ring/event core. */
#include "host/t26_route.inc"

void b04_t26_init(void)
{
    char line[200];
    if (b04_t26_inited) return;
    b04_t26_inited = 1;
    b04_t26_on = t26_read_on_option("sdmc:/muramasa/b04-t26-trace.txt", "B04_T26_TRACE");
    if (!b04_t26_on) {
        b04_t26_route_init();
        return;
    }
#ifdef __SWITCH__
    snprintf(b04_t26_clock, sizeof(b04_t26_clock), "arm19200");
#else
    snprintf(b04_t26_clock, sizeof(b04_t26_clock), "qpc_us");
#endif
    t26_events = (T26EventSlot *)calloc((size_t)T26_TIDS * T26_EVENT_RING,
                                        sizeof(*t26_events));
    t26_waits = (T26WaitSlot *)calloc((size_t)T26_TIDS * T26_WAIT_RING,
                                      sizeof(*t26_waits));
    t26_fsnap = (T26FrameSnap *)calloc(T26_FRAME_SLOTS, sizeof(*t26_fsnap));
    t26_fout = (T26FrameOut *)calloc(T26_FRAME_CAP, sizeof(*t26_fout));
    if (!t26_events || !t26_waits || !t26_fsnap || !t26_fout) {
        b04_t26_on = 0;
        b04_sw_evidence("T26 allocation_failed");
        return;
    }
    s11_trace_init();
    s13_scope_init();
    t26_thread_gen[0] = 1u;
    t26_thread_start_va[0] = 0u;
    /* The generated T04-R wrappers are already present; enabling the gate
     * only turns their existing exact entry/exit accounting on when T26 is
     * explicitly requested. */
    b04_t04r_gate = 1;
    b04_t26_event_push(T26_EV_THREAD_START, 0u, 0u, 0u, 0u, 1u, 0u,
                       0u, 0u, 0);
    snprintf(line, sizeof(line),
             "T26_TRACE on=1 clock=%s event_ring=%u wait_ring=%u frame_cap=%u",
             b04_t26_clock, (unsigned)T26_EVENT_RING,
             (unsigned)T26_WAIT_RING, (unsigned)T26_FRAME_CAP);
    b04_t26_evidence(line);
    b04_t26_route_init();
#ifdef __SWITCH__
    if(b04_t26_route_enabled())
        s24_csv_requested=t26_read_on_option("sdmc:/muramasa/b04-s24-ramlog.txt",NULL);
#endif
    b04_t27_init();
}

void b04_t26_finish(void)
{
    char line[260];
    static int finished;
    if (finished) return;
    finished = 1;
    if (b04_t26_on) {
        b04_t26_flush();
        s11_dump();
        s13_scope_dump();
        t26_write_phases();
        b04_t26_p0_report();
        b04_stbfont_t26_report();
        b04_stbfont_t26_p2_report();
        b04_t26_route_finish();
        b04_t27_finish();
        b04_t27_npa_cache_report();
        b04_t27_img_cache_report();
        { extern void b04_t34_gbal_report(void); b04_t34_gbal_report(); }
        b04_t28_config_report();
        b04_s7_report();
        { extern void b04_t32_config_report(void); b04_t32_config_report(); }
        b04_t29_config_report();
        b04_t28_async_shutdown();
        b04_t28_async_report();
        b04_t29_prefetch_shutdown();
        b04_t29_prefetch_report();
        { extern void b04_s8_finish(void); b04_s8_finish(); }
        /* The route monitor exits before normal guest shutdown. */
        b04_t30a_report();
        { extern void b04_t30b_locale_report(void); b04_t30b_locale_report(); }
        snprintf(line, sizeof(line),
                 "T26_END ev_over=%llu ev_drop=%llu wait_over=%llu wait_drop=%llu "
                 "first_seq=%u first_tick=%llu first_gate_seq=%u first_gate_tick=%llu "
                 "gate_opens=%u story_started=%u",
                 (unsigned long long)t26_event_overwritten,
                 (unsigned long long)t26_event_dropped,
                 (unsigned long long)t26_wait_overwritten,
                 (unsigned long long)t26_wait_dropped,
                 b04_t26_ld32(&t26_first_frame_seq),
                 (unsigned long long)t26_first_frame_tick,
                 b04_t26_ld32(&t26_first_frame_gate_seq),
                 (unsigned long long)t26_first_frame_gate_tick,
                 b04_t26_ld32(&t26_gate_opens),
                 b04_t26_ld32(&t26_story_started));
        b04_t26_evidence(line);
        {
            FILE *mf = fopen("sdmc:/muramasa/b04-t26-end.txt", "w");
            if (mf != NULL) { fprintf(mf, "%s\n", line); fclose(mf); }
        }
        b04_t26_close_files();
    } else {
        b04_t26_route_finish();
    }
}

int b04_t26_trace_enabled(void) { return b04_t26_on; }

#ifndef __SWITCH__
/* Targeted Win64 self-check for the T26 diagnostic path.  It exercises the
 * real gate mutation and WaitForMultipleObjects wrappers with synthetic guest
 * stack arguments, then verifies the bounded wait/event records. */
static int b04_t26_selftest(void)
{
    int pass = 1;
    uint32_t saved_esp = g_esp, saved_gate = b04_read32(0x00534818u);
    uint32_t saved_pc = g_insn_pc;
    int saved_tid = b04_thread_id;
    B04PlatformCall pc;
    B04GuestHandle *gate, *e1, *e2, *extra;
    uint32_t hva, seq;
    T26Wait w;
    memset(&pc, 0, sizeof(pc));
    if (!b04_t26_on) return 0;
    gate = make_guest_handle(B04_HANDLE_EVENT);
    e1 = make_guest_handle(B04_HANDLE_EVENT);
    e2 = make_guest_handle(B04_HANDLE_EVENT);
    extra = make_guest_handle(B04_HANDLE_EVENT);
    if (!gate || !e1 || !e2 || !extra) return 0;
    gate->event_manual = 1; gate->event_signaled = 0;
    e1->event_manual = 1; e1->event_signaled = 0;
    e2->event_manual = 1; e2->event_signaled = 0;
    extra->event_manual = 1; extra->event_signaled = 0;
    b04_write32(0x00534818u, gate->token);
    b04_thread_id = 3;
    g_insn_pc = 0x004809A2u;
    g_esp = B04_STACK_TOP - 0x500u;
    /* 1) real 0x448D3E caller marker + three events, closed gate. */
    b04_write32(g_esp, 0x00448D3Eu);
    b04_write32(g_esp + 4u, 3u);
    b04_write32(g_esp + 8u, extra->token);
    b04_write32(g_esp + 12u, 5u);
    b04_t26_note_pc(0x00480750u, "t26_selftest");
    do_reset_event(&pc, gate->token);
    hva = g_esp + 0x100u;
    b04_write32(g_esp, 0x004809B5u);
    b04_write32(g_esp + 4u, 3u);
    b04_write32(g_esp + 8u, hva);
    b04_write32(g_esp + 12u, 0u);
    b04_write32(g_esp + 16u, 5u);
    b04_write32(hva, e1->token);
    b04_write32(hva + 4u, e2->token);
    b04_write32(hva + 8u, extra->token);
    do_wait_for_multiple_objects(&pc);
    if (g_eax != 0x102u) pass = 0;
    seq = b04_t26_ld32(&t26_wait_seq[3]);
    if (!seq) pass = 0;
    else {
        T26WaitSlot *slot = t26_wait_slot(3u, seq);
        if (b04_t26_ld32(&slot->ver) != seq * 2u) pass = 0;
        w = slot->w;
        if (w.wf_caller != 0x00448D3Eu || w.caller != 0x00448D3Eu ||
            w.wf_mask != 3u || w.wf_extra != extra->token ||
            w.count != 3u || w.tokens[0] != e1->token ||
            w.tokens[1] != e2->token || w.tokens[2] != extra->token ||
            w.ret != 0x102u || w.timed_out != 1u || w.loops == 0u ||
            w.same_thread != 1u || w.closer_at_end != 3u ||
            w.cv_waits == 0u || w.gate_state_begin != 1u) pass = 0;
    }
    /* 2) real 0x448D93 caller marker, two events, short bounded wait. */
    b04_write32(g_esp, 0x00448D93u);
    b04_write32(g_esp + 4u, 3u);
    b04_write32(g_esp + 8u, 0xFFFFFFFFu);
    b04_write32(g_esp + 12u, 1u);
    b04_t26_note_pc(0x00480750u, "t26_selftest2");
    b04_write32(g_esp, 0x004809B5u);
    b04_write32(g_esp + 4u, 2u);
    b04_write32(g_esp + 8u, hva);
    b04_write32(g_esp + 12u, 0u);
    b04_write32(g_esp + 16u, 1u);
    do_wait_for_multiple_objects(&pc);
    seq = b04_t26_ld32(&t26_wait_seq[3]);
    if (g_eax != 0x102u || !seq) pass = 0;
    else {
        T26WaitSlot *slot = t26_wait_slot(3u, seq);
        w = slot->w;
        if (w.wf_caller != 0x00448D93u || w.count != 2u ||
            w.wf_extra != 0xFFFFFFFFu) pass = 0;
    }
    /* 3) cross-thread opener clears gate state and records the right closer. */
    b04_thread_id = 4;
    do_set_event(&pc, gate->token);
    if (b04_t26_ld32(&t26_gate_closed) != 0u) pass = 0;
    /* 4) open event write is recorded in the gate ring as a set. */
    b04_thread_id = 3;
    do_reset_event(&pc, gate->token);
    if (b04_t26_ld32(&t26_gate_closed) != 1u ||
        b04_t26_ld32(&t26_gate_closer_tid) != 3u) pass = 0;
    b04_thread_id = saved_tid;
    g_esp = saved_esp;
    g_insn_pc = saved_pc;
    b04_write32(0x00534818u, saved_gate);
    b04_t26_flush();
    fprintf(stderr, "T26_SELFTEST ok=%d ev_seq=%u wait_seq=%u\n",
            pass, b04_t26_ld32(&t26_event_seq[3]),
            b04_t26_ld32(&t26_wait_seq[3]));
    fflush(stderr);
    return pass;
}
#endif

#endif /* B04_T26_HOOKS_INC */
