#ifndef B04_REENTRY_FRAME_H
#define B04_REENTRY_FRAME_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Ticket 20 / T44.2: return and re-entry contract between the native executor
 * and guest functions.
 *
 * The executor owns the canonical PC, object id and register snapshot.  A
 * successful native->guest dispatch pushes one frame and performs exactly one
 * gate operation.  A guest may explicitly enter a native callback; that
 * callback may dispatch a nested guest frame.  When any guest returns, the
 * context enters RETURN_PENDING and keeps the frame, PC, object and registers
 * un-restored until the owner thread settles the matching return token.  Any
 * dispatch/callback attempt in that window is rejected before a gate event or
 * state write.
 *
 * Settle contract:
 *   normal: next_pc = frame.normal_next_pc, x0 = return_value, x1 = 0
 *   divert: next_pc = frame.divert_pc,      x0 = return_value, x1 = 1
 *   error:  next_pc = frame.error_next_pc,  x0 = error_code,   x1 = 2
 * All other caller registers and the caller object id are restored from the
 * frame snapshot; x0/x1 become active in the resulting register mask.
 */

#define RF_MAX_DEPTH      8u
#define RF_REG_COUNT      16u
#define RF_REG_MASK_ALL   0xFFFFu
#define RF_RESULT_MASK    0x0003u

#define RF_CONTEXT_MAGIC  0x31464652u /* "RFF1" */

typedef enum RfStatus {
    RF_OK = 0,
    RF_ERR_ARG,
    RF_ERR_THREAD,
    RF_ERR_STATE,
    RF_ERR_REENTRY,
    RF_ERR_DOUBLE_DISPATCH,
    RF_ERR_DOUBLE_RETURN,
    RF_ERR_STACK,
    RF_ERR_FRAME,
    RF_ERR_TOKEN,
    RF_ERR_RETURN,
    RF_ERR_REGISTERS,
    RF_ERR_SETTLE
} RfStatus;

typedef enum RfPhase {
    RF_PHASE_NATIVE = 0,
    RF_PHASE_GUEST = 1,
    RF_PHASE_CALLBACK_NATIVE = 2,
    RF_PHASE_RETURN_PENDING = 3,
    RF_PHASE_CLOSED = 4
} RfPhase;

typedef enum RfReturnKind {
    RF_RETURN_NORMAL = 0,
    RF_RETURN_DIVERT = 1,
    RF_RETURN_ERROR = 2
} RfReturnKind;

typedef enum RfFrameState {
    RF_FRAME_GUEST = 1,
    RF_FRAME_CALLBACK = 2
} RfFrameState;

typedef struct RfRegisters {
    uint32_t mask;
    uint32_t reserved;
    uint64_t x[RF_REG_COUNT];
} RfRegisters;

typedef struct RfFrame {
    uint32_t frame_id;
    uint32_t state;
    uint32_t owner_thread;
    uint32_t caller_object_id;
    uint32_t target_object_id;
    uint32_t call_site_pc;
    uint32_t normal_next_pc;
    uint32_t error_next_pc;
    uint32_t allowed_mask;
    uint32_t return_token;
    uint32_t return_kind;
    uint32_t return_value;
    uint32_t error_code;
    uint32_t divert_pc;
    RfRegisters caller_regs;
    RfRegisters guest_regs;
    RfRegisters return_regs;
} RfFrame;

typedef struct RfContext {
    uint32_t magic;
    uint32_t instance_id;
    uint32_t generation;
    uint32_t owner_thread;
    uint32_t phase;
    uint32_t depth;
    uint32_t max_depth_seen;
    uint32_t pc;
    uint32_t object_id;
    RfRegisters regs;
    RfFrame frames[RF_MAX_DEPTH];
    uint32_t next_frame_id;
    uint32_t next_return_token;
    uint32_t dispatch_count;
    uint32_t gate_count;
    uint32_t guest_return_count;
    uint32_t settle_count;
    uint32_t callback_enter_count;
    uint32_t callback_return_count;
    uint32_t pending_return_token;
    uint32_t last_return_kind;
    uint32_t last_return_value;
    uint32_t last_error_code;
    uint32_t reentry_blocks;
    uint32_t double_dispatch_blocks;
    uint32_t double_return_blocks;
    uint32_t wrong_thread_blocks;
    uint32_t invalid_return_blocks;
} RfContext;

typedef struct RfDispatchInfo {
    uint32_t frame_id;
    uint32_t depth;
    uint32_t caller_object_id;
    uint32_t target_object_id;
    uint32_t call_site_pc;
} RfDispatchInfo;

typedef struct RfReturnInfo {
    uint32_t kind;
    uint32_t frame_id;
    uint32_t frame_target_object_id;
    uint32_t depth;
    uint32_t next_pc;
    uint32_t object_id;
    uint32_t return_value;
    uint32_t error_code;
    uint32_t return_token;
    RfRegisters regs;
} RfReturnInfo;

const char *rf_status_name(RfStatus status);
const char *rf_phase_name(RfPhase phase);
const char *rf_return_kind_name(RfReturnKind kind);

RfStatus rf_init(RfContext *ctx, uint32_t instance_id, uint32_t generation,
                 uint32_t owner_thread, uint32_t initial_pc,
                 uint32_t initial_object_id, const RfRegisters *initial_regs);
void rf_close(RfContext *ctx);

/* Native executor dispatches a guest call (outer entry or callback nested). */
RfStatus rf_native_dispatch_guest(RfContext *ctx, uint32_t thread,
                                  uint32_t call_site_pc,
                                  uint32_t normal_next_pc,
                                  uint32_t error_next_pc,
                                  uint32_t target_object_id,
                                  const RfRegisters *call_regs,
                                  RfDispatchInfo *info);

/* Explicit guest->native callback transition on the active guest frame. */
RfStatus rf_guest_enter_callback(RfContext *ctx, uint32_t thread,
                                 uint32_t frame_id);
RfStatus rf_native_callback_return(RfContext *ctx, uint32_t thread,
                                   uint32_t frame_id, uint32_t return_value);

/* Guest observes a return; state stays pending until the matching settle. */
RfStatus rf_guest_return(RfContext *ctx, uint32_t thread, uint32_t frame_id,
                         RfReturnKind kind, uint32_t return_value,
                         uint32_t error_code, uint32_t divert_pc,
                         const RfRegisters *guest_regs);

/* Native executor restores the frame and next original position atomically. */
RfStatus rf_native_settle_return(RfContext *ctx, uint32_t thread,
                                 uint32_t return_token, RfReturnInfo *info);

/* Structural and gate-count invariant check for offline fixtures. */
int rf_validate(const RfContext *ctx);

#ifdef __cplusplus
}
#endif

#endif
