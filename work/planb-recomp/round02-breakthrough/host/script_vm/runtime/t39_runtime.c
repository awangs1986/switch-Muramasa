#include "t39_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *t39_alloc(size_t n) { return malloc(n); }
static void  t39_free(void *p)   { free(p); }

static BcrError t39_dispatch(void *ctx, const BcrCommand *cmd, BcrEngineReply *reply)
{
    T39Session *s = (T39Session *)ctx;
    if (!s || !cmd || !reply) return BCR_ERR_NULL_ARGUMENT;

    if (s->mode == T39_MODE_SHADOW) {
        /* Shadow mode: record-only! NEVER dispatch to the real engine. */
        ++s->stats.shadow_cmds;
        if (cmd->kind == BCR_KIND_SHOW_TEXT) ++s->stats.show_cmds;
        reply->disposition = BCR_DISPOSE_IMMEDIATE;
        reply->result_code = 0;
        reply->result_value = cmd->sequence;
        return BCR_OK;
    }

    if (s->mode == T39_MODE_NATIVE) {
        ++s->stats.native_cmds;
        if (cmd->kind == BCR_KIND_SHOW_TEXT) {
            ++s->stats.show_cmds;
            if (s->real_show) {
                int rc = s->real_show(s->real_ctx,
                                      cmd->params.value.show_text.text_id,
                                      cmd->params.value.show_text.text);
                if (rc != 0) {
                    reply->disposition = BCR_DISPOSE_REJECT_PRECOMMIT;
                    reply->result_code = rc;
                    reply->result_value = 0u;
                    return BCR_OK;
                }
            }
            ++s->stats.visible_lines;
        }
        reply->disposition = BCR_DISPOSE_IMMEDIATE;
        reply->result_code = 0;
        reply->result_value = cmd->sequence;
        return BCR_OK;
    }

    reply->disposition = BCR_DISPOSE_REJECT_PRECOMMIT;
    reply->result_code = -1;
    reply->result_value = 0u;
    return BCR_OK;
}

T39Mode t39_parse_mode(const char *text)
{
    if (!text) return T39_MODE_OFF;
    if (strcmp(text, "native") == 0) return T39_MODE_NATIVE;
    if (strcmp(text, "shadow") == 0) return T39_MODE_SHADOW;
    return T39_MODE_OFF;
}

void t39_session_init(T39Session *s, T39Mode mode, T39RealShowFn real_show, void *real_ctx)
{
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->mode = mode;
    s->stats.mode = (uint32_t)mode;
    s->real_show = real_show;
    s->real_ctx = real_ctx;
    ref_trace_init(&s->trace, mode != T39_MODE_OFF);
    script_vm_init(&s->vm, VM_DEFAULT_INPUT_MASK);
    BcrBackendOps ops;
    ops.context = s;
    ops.dispatch = t39_dispatch;
    (void)bcr_backend_init(&s->backend, 1u, &ops);
}

void t39_session_close(T39Session *s)
{
    if (!s) return;
    if (s->bound) {
        script_unbind(&s->inst);
        s->bound = 0;
    }
    if (s->mounted) {
        script_unmount(&s->pkg);
        s->mounted = 0;
    }
}

int t39_session_mount(T39Session *s, const uint8_t *pack_bytes, size_t pack_len,
                      const ScriptRequirements *req, uint64_t instance_id,
                      uint64_t generation, uint64_t target, uint8_t visible_flag)
{
    if (!s) return 0;
    if (s->mode == T39_MODE_OFF) {
        ++s->stats.preflight_fallback;
        return 0;
    }
    if (!pack_bytes || pack_len == 0u || !req) {
        ++s->stats.preflight_fallback;
        ++s->stats.fallback_missing_pack;
        return 0;
    }
    enum ScriptError why = SP_OK;
    enum MountResult mr = script_mount(&s->pkg, pack_bytes, pack_len, req,
                                       SP_MAX_BYTES, t39_alloc, t39_free, &why);
    if (mr != MOUNT_OK) {
        ++s->stats.preflight_fallback;
        ++s->stats.fallback_mount_err;
        return 0;
    }
    s->mounted = 1;
    if (!script_bind(&s->inst, s->pkg, instance_id, generation, target)) {
        t39_session_close(s);
        ++s->stats.preflight_fallback;
        ++s->stats.fallback_mount_err;
        return 0;
    }
    s->bound = 1;
    s->inst.slots[0] = visible_flag ? 1u : 0u;
    (void)bcr_backend_bind_instance(&s->backend, instance_id, generation, 1u);
    ++s->stats.preflight_ok;
    return 1;
}

enum VmState t39_session_run(T39Session *s, uint64_t owner_thread, uint32_t budget)
{
    if (!s || !s->bound || s->mode == T39_MODE_OFF) return VM_UNSUPPORTED;
    s->backend.owner_thread = owner_thread;
    VmStepOutput out;
    memset(&out, 0, sizeof(out));
    enum VmState st = script_vm_step(&s->vm, &s->inst, &s->backend,
                                     owner_thread, budget, &out);
    s->stats.native_steps = (uint32_t)s->vm.native_steps;
    s->stats.ref_eval_count = (uint32_t)s->vm.guest_eval_count;
    s->stats.final_vm_state = (uint32_t)st;
    if (st == VM_WAIT_INPUT) {
        ++s->stats.wait_count;
    }
    /* Mirror event into bounded reference trace (no raw pointers). */
    RefEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.entry = (st == VM_WAIT_INPUT) ? REF_ENTRY_WAIT : REF_ENTRY_ENGINE_CMD;
    ev.caller_site = 0x00438820u;
    ev.logical_obj_id = ref_trace_map_obj(&s->trace, s->inst.target);
    ev.instance_id = (uint32_t)s->inst.id;
    ev.generation = (uint32_t)s->inst.generation;
    ev.clock_source = REF_CLK_NONE;
    ev.effect_order = s->stats.native_cmds + s->stats.shadow_cmds;
    ev.after.pc = s->inst.pc;
    ev.after.visible_flag = s->inst.slots[0];
    ev.after.effect_count = ev.effect_order;
    (void)ref_trace_record(&s->trace, &ev);
    return st;
}

int t39_session_ack(T39Session *s, const BcrCompletion *completion)
{
    if (!s || !completion) return 0;
    int ok = script_vm_on_ack(&s->vm, completion);
    if (!ok) ++s->stats.duplicate_acks;
    return ok;
}

int t39_session_advance(T39Session *s, uint64_t input_mask)
{
    if (!s || !s->bound) return 0;
    int ok = script_vm_on_input(&s->vm, s->inst.id, s->inst.generation, input_mask);
    if (ok) {
        ++s->stats.advance_count;
        RefEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.entry = REF_ENTRY_ADVANCE;
        ev.caller_site = 0x00438820u;
        ev.logical_obj_id = ref_trace_map_obj(&s->trace, s->inst.target);
        ev.instance_id = (uint32_t)s->inst.id;
        ev.generation = (uint32_t)s->inst.generation;
        ev.after.pc = s->inst.pc;
        (void)ref_trace_record(&s->trace, &ev);
    }
    return ok;
}

void t39_format_report(const T39Session *s, const char *tag, char *buf, size_t cap)
{
    if (!s || !buf || cap == 0u) return;
    const char *mname = (s->mode == T39_MODE_NATIVE) ? "native"
                      : (s->mode == T39_MODE_SHADOW) ? "shadow" : "off";
    snprintf(buf, cap,
             "T39_SLICE tag=%s mode=%s pre_ok=%u pre_fb=%u miss=%u mnt_err=%u "
             "native_steps=%u ref_scan=%u ref_eval=%u shadow_cmds=%u "
             "native_cmds=%u visible=%u waits=%u adv=%u vm_state=%s",
             tag ? tag : "default", mname,
             s->stats.preflight_ok, s->stats.preflight_fallback,
             s->stats.fallback_missing_pack, s->stats.fallback_mount_err,
             s->stats.native_steps, s->stats.ref_scan_count,
             s->stats.ref_eval_count, s->stats.shadow_cmds,
             s->stats.native_cmds, s->stats.visible_lines,
             s->stats.wait_count, s->stats.advance_count,
             script_vm_state_name((enum VmState)s->stats.final_vm_state));
}
