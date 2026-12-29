/*
 * executor_facade.c - bounded single-library integration facade for the ten
 * merged script_vm C11 modules.  The implementation only glues the existing
 * public module contracts together; it does not modify or bypass any module.
 */
#include "executor_facade.h"

#include <stdlib.h>
#include <string.h>

static void *facade_default_allocate(size_t size)
{
    return malloc(size);
}

static void facade_default_release(void *memory)
{
    free(memory);
}

static uint32_t wait_reason_for_kind(WsgWaitKind kind)
{
    switch (kind) {
    case WSG_WAIT_TIMER:
        return (uint32_t)WSG_REASON_TIMER_DEADLINE;
    case WSG_WAIT_VOICE:
        return (uint32_t)WSG_REASON_VOICE_TRACK_END;
    case WSG_WAIT_ANIMATION:
        return (uint32_t)WSG_REASON_ANIMATION_END;
    case WSG_WAIT_INPUT:
        return (uint32_t)WSG_REASON_INPUT_MASK;
    case WSG_WAIT_RESOURCE:
        return (uint32_t)WSG_REASON_RESOURCE_READY;
    default:
        return 0u;
    }
}

int executor_facade_init(ExecutorFacade *facade,
                         const ExecutorFacadeConfig *config)
{
    ExecutorFacadeConfig cfg;

    if (facade == NULL || config == NULL) {
        return 0;
    }
    if (config->owner_thread == 0u || config->instance_id == 0u ||
        config->generation == 0u || config->script_id == 0u ||
        config->script_version == 0u || config->vm_ops == NULL ||
        config->vm_ops->dispatch == NULL || config->recovery_ops == NULL ||
        config->recovery_ops->dispatch == NULL) {
        return 0;
    }
    if ((config->allocate == NULL) != (config->release == NULL)) {
        return 0;
    }

    cfg = *config;
    if (cfg.target_object_id == 0u) {
        cfg.target_object_id = cfg.instance_id;
    }
    if (cfg.scene_generation == 0u) {
        cfg.scene_generation = 1u;
    }
    if (cfg.input_mask == 0u) {
        cfg.input_mask = (uint64_t)VM_DEFAULT_INPUT_MASK;
    }
    if (cfg.mount_budget == 0u) {
        cfg.mount_budget = 4096u;
    }
    if (cfg.allocate == NULL) {
        cfg.allocate = facade_default_allocate;
        cfg.release = facade_default_release;
    }

    memset(facade, 0, sizeof(*facade));
    facade->config = cfg;

    if (bcr_backend_init(&facade->vm_backend, cfg.owner_thread,
                         cfg.vm_ops) != BCR_OK) {
        goto fail;
    }
    if (bcr_backend_bind_instance(&facade->vm_backend, cfg.instance_id,
                                  cfg.generation, cfg.owner_thread) != BCR_OK) {
        goto fail;
    }
    if (rcv_session_init(&facade->recovery, cfg.owner_thread,
                         cfg.recovery_ops) != BCR_OK) {
        goto fail;
    }
    if (rcv_bind_instance(&facade->recovery, cfg.instance_id, cfg.generation,
                          cfg.owner_thread) != BCR_OK) {
        goto fail;
    }
    if (wsg_init(&facade->waits, cfg.owner_thread) != WSG_OK) {
        goto fail;
    }
    if (wsg_bind_instance(&facade->waits, cfg.instance_id, cfg.generation,
                          cfg.owner_thread) != WSG_OK) {
        goto fail;
    }
    rr_init(&facade->resources, (uint32_t)cfg.instance_id,
            cfg.scene_generation);
    ac_init(&facade->audio, false);
    lc_init(&facade->layers, cfg.scene_generation);
    if (motion_init(&facade->motion, 0u) != MOTION_OK) {
        goto fail;
    }
    input_init(&facade->input);
    if (input_bind_instance(&facade->input, cfg.instance_id,
                            cfg.generation) != INPUT_OK) {
        goto fail;
    }
    save_state_slot_store_init(&facade->save_slots);
    save_state_init(&facade->save_live);
    if (edi_init(&facade->edge_inputs, cfg.owner_thread) != EDI_OK) {
        goto fail;
    }
    if (dr_init(&facade->inflight, cfg.owner_thread) != DR_OK) {
        goto fail;
    }

    facade->initialized = 1;
    return 1;

fail:
    memset(facade, 0, sizeof(*facade));
    return 0;
}

void executor_facade_close(ExecutorFacade *facade)
{
    if (facade == NULL) {
        return;
    }
    if (facade->has_instance || facade->instance.package != NULL) {
        script_unbind(&facade->instance);
    }
    if (facade->package != NULL) {
        script_unmount(&facade->package);
    }
    if (facade->has_rewrite) {
        rewrite_map_free(&facade->rewrite);
    }
    facade->has_instance = 0;
    facade->has_vm = 0;
    facade->has_rewrite = 0;
    facade->has_package_info = 0;
    facade->has_switch = 0;
    facade->initialized = 0;
}

RewriteStatus executor_facade_prepare_script(ExecutorFacade *facade,
                                             const char *guest_path,
                                             const uint8_t *source,
                                             uint32_t source_size,
                                             uint32_t direction_flag)
{
    RewriteRequest request;
    RewriteStatus status;

    if (facade == NULL || !facade->initialized) {
        return REWRITE_ERR_ARGUMENT;
    }
    if (source_size != 0u && source == NULL) {
        return REWRITE_ERR_ARGUMENT;
    }

    if (facade->has_rewrite) {
        rewrite_map_free(&facade->rewrite);
    }
    memset(&facade->rewrite, 0, sizeof(facade->rewrite));
    facade->has_rewrite = 0;
    facade->has_package_info = 0;
    memset(&facade->package_info, 0, sizeof(facade->package_info));

    memset(&request, 0, sizeof(request));
    request.guest_path = guest_path;
    request.source = source;
    request.source_size = source_size;
    request.direction_flag = direction_flag;
    request.rewrite_rule_version = REWRITE_RULE_VERSION;
    request.input_rewritten_flag = 0u;
    request.expected_source_sha256 = NULL;

    status = rewrite_map_rewrite(&request, &facade->rewrite);
    if (status != REWRITE_OK) {
        return status;
    }

    facade->has_rewrite = 1;
    facade->package_info.package_id = 0x164u;
    facade->package_info.package_version = 3u;
    facade->package_info.script_id = facade->config.script_id;
    facade->package_info.script_version = facade->config.script_version;
    facade->package_info.rewrite_rule_version =
        facade->rewrite.identity.rewrite_rule_version;
    facade->package_info.source_size = facade->rewrite.original_size;
    facade->package_info.converted_size = facade->rewrite.byte_count;
    memcpy(facade->package_info.source_sha256,
           facade->rewrite.identity.source_sha256, SAVE_SHA256_SIZE);
    facade->has_package_info = 1;
    return REWRITE_OK;
}

enum MountResult executor_facade_mount_program(ExecutorFacade *facade,
                                                const uint8_t *pack_bytes,
                                                size_t pack_len,
                                                const ScriptRequirements *expected,
                                                enum ScriptError *why)
{
    enum ScriptError local_why = SP_ARGUMENT;
    enum ScriptError *why_out;
    enum MountResult mounted;

    if (facade == NULL || !facade->initialized) {
        if (why != NULL) {
            *why = SP_ARGUMENT;
        }
        return MOUNT_ARGUMENT;
    }
    if (facade->package != NULL || facade->instance.package != NULL ||
        facade->has_instance || facade->has_vm) {
        if (why != NULL) {
            *why = SP_ARGUMENT;
        }
        return MOUNT_ARGUMENT;
    }
    why_out = (why != NULL) ? why : &local_why;
    mounted = script_mount(&facade->package, pack_bytes, pack_len, expected,
                           facade->config.mount_budget,
                           facade->config.allocate, facade->config.release,
                           why_out);
    if (mounted != MOUNT_OK) {
        return mounted;
    }
    if (!script_bind(&facade->instance, facade->package,
                     facade->config.instance_id, facade->config.generation,
                     facade->config.target_object_id)) {
        script_unmount(&facade->package);
        if (why != NULL) {
            *why = SP_ARGUMENT;
        }
        return MOUNT_ARGUMENT;
    }
    facade->has_instance = 1;
    script_vm_init(&facade->vm, facade->config.input_mask);
    facade->has_vm = 1;
    if (why != NULL) {
        *why = SP_OK;
    }
    return MOUNT_OK;
}

enum VmState executor_facade_run_vm(ExecutorFacade *facade, uint32_t budget,
                                    VmStepOutput *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (facade == NULL || !facade->initialized || !facade->has_instance ||
        !facade->has_vm) {
        return VM_FAULT;
    }
    return script_vm_step(&facade->vm, &facade->instance,
                          &facade->vm_backend, facade->config.owner_thread,
                          budget, out);
}

int executor_facade_ack_vm(ExecutorFacade *facade,
                           const BcrCompletion *completion)
{
    if (facade == NULL || !facade->initialized || !facade->has_vm) {
        return 0;
    }
    return script_vm_on_ack(&facade->vm, completion);
}

int executor_facade_input_vm(ExecutorFacade *facade, uint64_t input_mask)
{
    if (facade == NULL || !facade->initialized || !facade->has_vm) {
        return 0;
    }
    return script_vm_on_input(&facade->vm, facade->config.instance_id,
                              facade->config.generation, input_mask);
}

enum VmExprStatus executor_facade_eval_expr(ExecutorFacade *facade,
                                            const VmExprProgram *program,
                                            VmExprEffectFn effect,
                                            void *effect_context,
                                            uint32_t budget,
                                            VmExprValue *out)
{
    if (facade == NULL || !facade->initialized || program == NULL ||
        out == NULL) {
        return VM_EXPR_ERR_ARGUMENT;
    }
    vm_expr_init(&facade->expr_vm);
    return vm_expr_eval(&facade->expr_vm, program, effect, effect_context,
                        budget, out);
}

void executor_facade_ctrl_init(ExecutorFacade *facade, uint64_t input_mask,
                               uint32_t recursion_limit)
{
    if (facade == NULL || !facade->initialized) {
        return;
    }
    vm_ctrl_init(&facade->ctrl_vm, facade->config.instance_id,
                 facade->config.generation, input_mask, recursion_limit);
}

enum VmCtrlState executor_facade_ctrl_step(ExecutorFacade *facade,
                                           const VmCtrlProgram *program,
                                           VmCtrlEffectFn effect,
                                           void *effect_context,
                                           uint32_t budget,
                                           VmCtrlStepOutput *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (facade == NULL || !facade->initialized || program == NULL ||
        out == NULL) {
        return VC_FAULT;
    }
    return vm_ctrl_step(&facade->ctrl_vm, program, effect, effect_context,
                        budget, out);
}

int executor_facade_ctrl_input(ExecutorFacade *facade, uint64_t input_mask)
{
    if (facade == NULL || !facade->initialized) {
        return 0;
    }
    return vm_ctrl_on_input(&facade->ctrl_vm, facade->config.instance_id,
                            facade->config.generation, input_mask);
}

int executor_facade_ctrl_resume(ExecutorFacade *facade)
{
    if (facade == NULL || !facade->initialized) {
        return 0;
    }
    return vm_ctrl_resume(&facade->ctrl_vm);
}

ObjStatus executor_facade_bind_target(ExecutorFacade *facade,
                                      ObjBinding *binding,
                                      uint32_t binding_id,
                                      const ObjDesc *desc,
                                      ObjTarget *target,
                                      const ObjInit *init,
                                      const ObjCallbacks *callbacks,
                                      ObjBindReport *report)
{
    ObjStatus status;

    if (facade == NULL || !facade->initialized || binding == NULL ||
        desc == NULL || target == NULL || init == NULL) {
        return OBJ_ERR_ARG;
    }
    status = obj_binding_init(binding, binding_id, desc);
    if (status != OBJ_OK) {
        return status;
    }
    status = obj_binding_attach(binding, target);
    if (status != OBJ_OK) {
        obj_binding_close(binding);
        return status;
    }
    status = obj_binding_apply(binding, init, callbacks, report);
    if (status != OBJ_OK) {
        obj_binding_close(binding);
    }
    return status;
}

RfStatus executor_facade_reentry_init(ExecutorFacade *facade,
                                      uint32_t initial_pc,
                                      uint32_t initial_object_id,
                                      const RfRegisters *initial_regs)
{
    if (facade == NULL || !facade->initialized) {
        return RF_ERR_ARG;
    }
    return rf_init(&facade->reentry, (uint32_t)facade->config.instance_id,
                   (uint32_t)facade->config.generation,
                   (uint32_t)facade->config.owner_thread, initial_pc,
                   initial_object_id, initial_regs);
}

RfStatus executor_facade_reentry_dispatch(ExecutorFacade *facade,
                                          uint32_t call_site_pc,
                                          uint32_t normal_next_pc,
                                          uint32_t error_next_pc,
                                          uint32_t target_object_id,
                                          const RfRegisters *call_regs,
                                          RfDispatchInfo *info)
{
    if (facade == NULL || !facade->initialized) {
        return RF_ERR_ARG;
    }
    return rf_native_dispatch_guest(&facade->reentry,
                                    (uint32_t)facade->config.owner_thread,
                                    call_site_pc, normal_next_pc,
                                    error_next_pc, target_object_id,
                                    call_regs, info);
}

RfStatus executor_facade_reentry_enter_callback(ExecutorFacade *facade,
                                                uint32_t frame_id)
{
    if (facade == NULL || !facade->initialized) {
        return RF_ERR_ARG;
    }
    return rf_guest_enter_callback(&facade->reentry,
                                   (uint32_t)facade->config.owner_thread,
                                   frame_id);
}

RfStatus executor_facade_reentry_callback_return(ExecutorFacade *facade,
                                                 uint32_t frame_id,
                                                 uint32_t return_value)
{
    if (facade == NULL || !facade->initialized) {
        return RF_ERR_ARG;
    }
    return rf_native_callback_return(&facade->reentry,
                                     (uint32_t)facade->config.owner_thread,
                                     frame_id, return_value);
}

RfStatus executor_facade_reentry_return(ExecutorFacade *facade,
                                        uint32_t frame_id,
                                        RfReturnKind kind,
                                        uint32_t return_value,
                                        uint32_t error_code,
                                        uint32_t divert_pc,
                                        const RfRegisters *guest_regs)
{
    if (facade == NULL || !facade->initialized) {
        return RF_ERR_ARG;
    }
    return rf_guest_return(&facade->reentry,
                           (uint32_t)facade->config.owner_thread, frame_id,
                           kind, return_value, error_code, divert_pc,
                           guest_regs);
}

RfStatus executor_facade_reentry_settle(ExecutorFacade *facade,
                                        uint32_t return_token,
                                        RfReturnInfo *info)
{
    if (facade == NULL || !facade->initialized) {
        return RF_ERR_ARG;
    }
    return rf_native_settle_return(&facade->reentry,
                                   (uint32_t)facade->config.owner_thread,
                                   return_token, info);
}

WsgError executor_facade_arm_wait(ExecutorFacade *facade,
                                  WsgWaitKind kind, uint32_t id,
                                  uint32_t aux_id, uint64_t mask,
                                  uint32_t resume_statement_no,
                                  uint64_t timeout_tick, uint64_t *wait_id)
{
    WsgWaitSpec spec;
    uint32_t reason;

    if (facade == NULL || !facade->initialized || wait_id == NULL) {
        return WSG_ERR_NULL_ARGUMENT;
    }
    reason = wait_reason_for_kind(kind);
    if (reason == 0u) {
        return WSG_ERR_BAD_KIND;
    }
    memset(&spec, 0, sizeof(spec));
    spec.instance_id = facade->config.instance_id;
    spec.generation = facade->config.generation;
    spec.caller_thread = facade->config.owner_thread;
    spec.kind = kind;
    spec.reason_code = reason;
    spec.condition.id = id;
    spec.condition.aux_id = aux_id;
    spec.condition.mask = mask;
    spec.origin.script_id = facade->config.script_id;
    spec.origin.script_version = facade->config.script_version;
    spec.origin.source_offset = resume_statement_no * 10u;
    spec.origin.converted_offset = resume_statement_no * 8u;
    spec.origin.statement_no = resume_statement_no + 100u;
    spec.resume_statement_no = resume_statement_no;
    spec.resume_offset = resume_statement_no * 8u;
    spec.timeout_tick = timeout_tick;
    return wsg_arm(&facade->waits, &spec, wait_id);
}

WsgError executor_facade_deliver_wait(ExecutorFacade *facade,
                                      uint64_t event_id, WsgWaitKind kind,
                                      uint64_t logical_tick,
                                      uint64_t payload_id,
                                      uint64_t payload_aux,
                                      uint64_t payload_mask,
                                      WsgDeliverResult *out)
{
    WsgEvent event;

    if (facade == NULL || !facade->initialized || out == NULL) {
        return WSG_ERR_NULL_ARGUMENT;
    }
    memset(&event, 0, sizeof(event));
    event.instance_id = facade->config.instance_id;
    event.generation = facade->config.generation;
    event.caller_thread = facade->config.owner_thread;
    event.event_id = event_id;
    event.kind = kind;
    event.logical_tick = logical_tick;
    event.payload_id = payload_id;
    event.payload_aux = payload_aux;
    event.payload_mask = payload_mask;
    return wsg_deliver_event(&facade->waits, &event, out);
}

DlgStatus executor_facade_dialogue_init(ExecutorFacade *facade,
                                        const DlgConfig *config)
{
    if (facade == NULL || !facade->initialized || config == NULL) {
        return DLG_ERR_ARGUMENT;
    }
    return dlg_init(&facade->dialogue, config);
}

DlgStatus executor_facade_dialogue_begin(ExecutorFacade *facade,
                                         const uint8_t *name,
                                         size_t name_len,
                                         const uint8_t *text,
                                         size_t text_len)
{
    if (facade == NULL || !facade->initialized) {
        return DLG_ERR_ARGUMENT;
    }
    return dlg_begin(&facade->dialogue, name, name_len, text, text_len);
}

DlgStatus executor_facade_dialogue_advance(ExecutorFacade *facade,
                                           int *advanced)
{
    if (facade == NULL || !facade->initialized) {
        return DLG_ERR_ARGUMENT;
    }
    return dlg_advance(&facade->dialogue, advanced);
}

DlgStatus executor_facade_dialogue_fast_forward(ExecutorFacade *facade,
                                                uint32_t *pages_advanced)
{
    if (facade == NULL || !facade->initialized) {
        return DLG_ERR_ARGUMENT;
    }
    return dlg_fast_forward(&facade->dialogue, pages_advanced);
}

DlgStatus executor_facade_consume_show_text(ExecutorFacade *facade,
                                            const BcrEffect *effect)
{
    DlgStatus status;
    size_t text_len;
    uint32_t pages_advanced = 0u;

    if (facade == NULL || !facade->initialized || effect == NULL ||
        effect->kind != BCR_KIND_SHOW_TEXT) {
        return DLG_ERR_ARGUMENT;
    }
    if (facade->dialogue.initialized == 0u) {
        return DLG_ERR_STATE;
    }
    text_len = strlen(effect->visible_text);
    if (text_len == 0u || text_len > (size_t)DLG_MAX_TEXT_BYTES) {
        return DLG_ERR_ARGUMENT;
    }
    status = dlg_begin(&facade->dialogue, NULL, 0u,
                       (const uint8_t *)effect->visible_text, text_len);
    if (status != DLG_OK) {
        return status;
    }
    return dlg_fast_forward(&facade->dialogue, &pages_advanced);
}

AcError executor_facade_audio_play(ExecutorFacade *facade, uint32_t channel,
                                   uint32_t cue_id, uint32_t clip_id,
                                   uint32_t volume, bool loop,
                                   uint32_t fade_in_frames,
                                   uint32_t statement_no,
                                   uint32_t *out_generation)
{
    AcOrigin origin;

    if (facade == NULL || !facade->initialized) {
        return AC_ERR_INVALID;
    }
    memset(&origin, 0, sizeof(origin));
    origin.script_id = facade->config.script_id;
    origin.statement_no = statement_no;
    origin.caller_thread = (uint32_t)facade->config.owner_thread;
    return ac_play(&facade->audio, channel, cue_id, clip_id, volume, loop,
                   fade_in_frames, &origin, out_generation);
}

SaveStatus executor_facade_save_write(ExecutorFacade *facade, uint32_t slot_id,
                                      const SaveState *state)
{
    if (facade == NULL || !facade->initialized) {
        return SAVE_ERR_ARGUMENT;
    }
    return save_state_slot_write(&facade->save_slots, slot_id, state);
}

SaveStatus executor_facade_save_read(ExecutorFacade *facade, uint32_t slot_id,
                                     const SaveRestoreContext *ctx,
                                     SaveState *state,
                                     SaveRestoreReport *out_report)
{
    if (facade == NULL || !facade->initialized) {
        return SAVE_ERR_ARGUMENT;
    }
    return save_state_slot_read(&facade->save_slots, slot_id, ctx, state,
                                out_report);
}

RswStatus executor_facade_switch_init(ExecutorFacade *facade,
                                      const RswState *initial)
{
    RswStatus status;

    if (facade == NULL || !facade->initialized || initial == NULL) {
        return RSW_ERR_NULL_ARGUMENT;
    }
    status = rsw_machine_init(&facade->switch_machine, initial);
    if (status == RSW_OK) {
        facade->switch_initial = *initial;
        facade->has_switch = 1;
    }
    return status;
}

RswStatus executor_facade_switch_to_reference(ExecutorFacade *facade,
                                               const RswSwitchRequest *request,
                                               RswHandoff *out_handoff)
{
    if (facade == NULL || !facade->initialized || !facade->has_switch) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    return rsw_switch_to_reference(&facade->switch_machine, request,
                                   out_handoff);
}

RswStatus executor_facade_switch_step_reference(ExecutorFacade *facade,
                                                const RswHandoff *handoff,
                                                const RswState *next_state)
{
    if (facade == NULL || !facade->initialized || !facade->has_switch) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    return rsw_commit_reference_step(&facade->switch_machine, handoff,
                                     next_state);
}

RswStatus executor_facade_switch_to_native(ExecutorFacade *facade,
                                           const RswHandoff *handoff,
                                           RswReturnInfo *out_info)
{
    if (facade == NULL || !facade->initialized || !facade->has_switch) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    return rsw_switch_to_native(&facade->switch_machine, handoff, out_info);
}

RswStatus executor_facade_switch_native_commit(ExecutorFacade *facade,
                                               const RswState *next_state)
{
    if (facade == NULL || !facade->initialized || !facade->has_switch) {
        return RSW_ERR_NOT_INITIALIZED;
    }
    return rsw_commit_native_step(&facade->switch_machine, next_state);
}
