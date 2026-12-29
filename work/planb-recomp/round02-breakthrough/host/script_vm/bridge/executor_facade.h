/*
 * executor_facade.h - single-library native script executor facade for the
 * ten merged C11 script_vm modules (PLAN B host bridge).
 *
 * The facade owns one fixed-size integration context and wires together:
 *   pack/instance, rewrite_map, command_record/wait_state/recovery_record,
 *   vm/vm_expr/vm_control, obj_bind/reentry_frame, engine_av, engine_ui,
 *   save_state, lifecycle (edge_input/inflight_drain) and switch_rt.
 *
 * All state is caller-owned and deterministic.  No module in this header
 * touches the real engine, file system, clock, random source or a device.
 * Temporary build outputs belong outside the repository.
 */
#ifndef B04_SCRIPT_VM_BRIDGE_EXECUTOR_FACADE_H
#define B04_SCRIPT_VM_BRIDGE_EXECUTOR_FACADE_H

#include <stddef.h>
#include <stdint.h>

#include "../pack/pack.h"
#include "../pack/instance.h"
#include "../rewrite/rewrite_map.h"
#include "../record/command_record.h"
#include "../record/wait_state.h"
#include "../record/recovery_record.h"
#include "../vm/vm.h"
#include "../vm/vm_expr.h"
#include "../vm/vm_control.h"
#include "../runtime/obj_bind.h"
#include "../runtime/reentry_frame.h"
#include "../engine_av/resource_resolver.h"
#include "../engine_av/audio_consumer.h"
#include "../engine_av/layer_consumer.h"
#include "../engine_ui/dialogue_consumer.h"
#include "../engine_ui/motion_consumer.h"
#include "../engine_ui/input_consumer.h"
#include "../save/save_state.h"
#include "../lifecycle/edge_input.h"
#include "../lifecycle/inflight_drain.h"
#include "../switch_rt/roundtrip_switch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ExecutorFacadeConfig {
    uint64_t owner_thread;       /* nonzero logical owner thread */
    uint64_t instance_id;        /* nonzero script instance id */
    uint64_t generation;         /* nonzero script/instance generation */
    uint64_t target_object_id;   /* 0 selects instance_id */
    uint32_t script_id;          /* nonzero logical script identity */
    uint32_t script_version;     /* nonzero logical script version */
    uint32_t scene_generation;   /* 0 selects 1 */
    uint64_t input_mask;         /* 0 selects 1 */
    size_t mount_budget;         /* 0 selects 4096 */
    ScriptAlloc allocate;        /* NULL selects malloc */
    ScriptFree release;          /* NULL selects free */
    const BcrBackendOps *vm_ops;       /* required deterministic dispatcher */
    const BcrBackendOps *recovery_ops; /* required deterministic dispatcher */
} ExecutorFacadeConfig;

typedef struct ExecutorFacade {
    ExecutorFacadeConfig config;
    int initialized;

    RewriteResult rewrite;
    SavePackageInfo package_info;
    int has_rewrite;
    int has_package_info;

    ScriptPackage *package;
    ScriptInstance instance;
    ScriptVm vm;
    BcrBackend vm_backend;
    int has_instance;
    int has_vm;

    VmExprVm expr_vm;
    VmCtrlVm ctrl_vm;

    RcvSession recovery;
    WsgManager waits;

    RfContext reentry;

    RrResolver resources;
    AcConsumer audio;
    LcConsumer layers;
    DlgSession dialogue;
    MotionConsumer motion;
    InputConsumer input;

    SaveSlotStore save_slots;
    SaveState save_live;

    EdiManager edge_inputs;
    DrManager inflight;

    RswMachine switch_machine;
    RswState switch_initial;
    int has_switch;
} ExecutorFacade;

/* Return 1 on success, 0 on invalid arguments or module rejection. */
int executor_facade_init(ExecutorFacade *facade,
                         const ExecutorFacadeConfig *config);
void executor_facade_close(ExecutorFacade *facade);

/* Pre-rewrite horizontal source text and populate package_info for save use. */
RewriteStatus executor_facade_prepare_script(ExecutorFacade *facade,
                                             const char *guest_path,
                                             const uint8_t *source,
                                             uint32_t source_size,
                                             uint32_t direction_flag);

/* Mount and bind one SP35 v1 pack using the configured allocator and budget. */
enum MountResult executor_facade_mount_program(ExecutorFacade *facade,
                                                const uint8_t *pack_bytes,
                                                size_t pack_len,
                                                const ScriptRequirements *expected,
                                                enum ScriptError *why);

enum VmState executor_facade_run_vm(ExecutorFacade *facade, uint32_t budget,
                                    VmStepOutput *out);
int executor_facade_ack_vm(ExecutorFacade *facade,
                           const BcrCompletion *completion);
int executor_facade_input_vm(ExecutorFacade *facade, uint64_t input_mask);

enum VmExprStatus executor_facade_eval_expr(ExecutorFacade *facade,
                                            const VmExprProgram *program,
                                            VmExprEffectFn effect,
                                            void *effect_context,
                                            uint32_t budget,
                                            VmExprValue *out);
void executor_facade_ctrl_init(ExecutorFacade *facade, uint64_t input_mask,
                               uint32_t recursion_limit);
enum VmCtrlState executor_facade_ctrl_step(ExecutorFacade *facade,
                                           const VmCtrlProgram *program,
                                           VmCtrlEffectFn effect,
                                           void *effect_context,
                                           uint32_t budget,
                                           VmCtrlStepOutput *out);
int executor_facade_ctrl_input(ExecutorFacade *facade, uint64_t input_mask);
int executor_facade_ctrl_resume(ExecutorFacade *facade);

ObjStatus executor_facade_bind_target(ExecutorFacade *facade,
                                      ObjBinding *binding,
                                      uint32_t binding_id,
                                      const ObjDesc *desc,
                                      ObjTarget *target,
                                      const ObjInit *init,
                                      const ObjCallbacks *callbacks,
                                      ObjBindReport *report);

RfStatus executor_facade_reentry_init(ExecutorFacade *facade,
                                      uint32_t initial_pc,
                                      uint32_t initial_object_id,
                                      const RfRegisters *initial_regs);
RfStatus executor_facade_reentry_dispatch(ExecutorFacade *facade,
                                          uint32_t call_site_pc,
                                          uint32_t normal_next_pc,
                                          uint32_t error_next_pc,
                                          uint32_t target_object_id,
                                          const RfRegisters *call_regs,
                                          RfDispatchInfo *info);
RfStatus executor_facade_reentry_enter_callback(ExecutorFacade *facade,
                                                uint32_t frame_id);
RfStatus executor_facade_reentry_callback_return(ExecutorFacade *facade,
                                                 uint32_t frame_id,
                                                 uint32_t return_value);
RfStatus executor_facade_reentry_return(ExecutorFacade *facade,
                                        uint32_t frame_id,
                                        RfReturnKind kind,
                                        uint32_t return_value,
                                        uint32_t error_code,
                                        uint32_t divert_pc,
                                        const RfRegisters *guest_regs);
RfStatus executor_facade_reentry_settle(ExecutorFacade *facade,
                                        uint32_t return_token,
                                        RfReturnInfo *info);

WsgError executor_facade_arm_wait(ExecutorFacade *facade,
                                  WsgWaitKind kind, uint32_t id,
                                  uint32_t aux_id, uint64_t mask,
                                  uint32_t resume_statement_no,
                                  uint64_t timeout_tick, uint64_t *wait_id);
WsgError executor_facade_deliver_wait(ExecutorFacade *facade,
                                      uint64_t event_id, WsgWaitKind kind,
                                      uint64_t logical_tick,
                                      uint64_t payload_id,
                                      uint64_t payload_aux,
                                      uint64_t payload_mask,
                                      WsgDeliverResult *out);

DlgStatus executor_facade_dialogue_init(ExecutorFacade *facade,
                                        const DlgConfig *config);
DlgStatus executor_facade_dialogue_begin(ExecutorFacade *facade,
                                         const uint8_t *name,
                                         size_t name_len,
                                         const uint8_t *text,
                                         size_t text_len);
DlgStatus executor_facade_dialogue_advance(ExecutorFacade *facade,
                                           int *advanced);
DlgStatus executor_facade_dialogue_fast_forward(ExecutorFacade *facade,
                                                uint32_t *pages_advanced);
DlgStatus executor_facade_consume_show_text(ExecutorFacade *facade,
                                            const BcrEffect *effect);

AcError executor_facade_audio_play(ExecutorFacade *facade, uint32_t channel,
                                   uint32_t cue_id, uint32_t clip_id,
                                   uint32_t volume, bool loop,
                                   uint32_t fade_in_frames,
                                   uint32_t statement_no,
                                   uint32_t *out_generation);

SaveStatus executor_facade_save_write(ExecutorFacade *facade, uint32_t slot_id,
                                      const SaveState *state);
SaveStatus executor_facade_save_read(ExecutorFacade *facade, uint32_t slot_id,
                                     const SaveRestoreContext *ctx,
                                     SaveState *state,
                                     SaveRestoreReport *out_report);

RswStatus executor_facade_switch_init(ExecutorFacade *facade,
                                      const RswState *initial);
RswStatus executor_facade_switch_to_reference(ExecutorFacade *facade,
                                               const RswSwitchRequest *request,
                                               RswHandoff *out_handoff);
RswStatus executor_facade_switch_step_reference(ExecutorFacade *facade,
                                                const RswHandoff *handoff,
                                                const RswState *next_state);
RswStatus executor_facade_switch_to_native(ExecutorFacade *facade,
                                           const RswHandoff *handoff,
                                           RswReturnInfo *out_info);
RswStatus executor_facade_switch_native_commit(ExecutorFacade *facade,
                                               const RswState *next_state);

#ifdef __cplusplus
}
#endif

#endif /* B04_SCRIPT_VM_BRIDGE_EXECUTOR_FACADE_H */
